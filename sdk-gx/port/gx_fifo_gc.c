/* gx_fifo_gc.c - the GameCube GX FIFO objects on top of the host write-gather replacement.
 *
 * Replaces sdk/dolphin/src/dolphin/gx/GXFifo.c (not compiled in the port): the SDK's own version programs the PI / CP FIFO
 * registers and takes watermark interrupts; here "the CPU FIFO linked to the GP FIFO" (what GXInit sets up) means writes land
 * in a host staging buffer that the front end parses at sync points (GXFlush, draw done, overflow). A CPU FIFO that is not the
 * GP FIFO (GXBeginDisplayList's) is written straight into the game's own buffer, with the hardware's overflow semantics.
 * Same structure as the Galaxy port's platform/src/gx/gx_fifo.cpp (without the player thread, raw chain, capture and fx gathering).
 */
#define PORT_GX_FIFO_BATCH_OWNER 1
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <dolphin/gx.h>
#include <dolphin/os.h>
#include "__gx.h"
#include "port/gx_dedup_core.h"   /* the decision core of the register shadow (Galaxy's gate; see gx_shadow.h) */
#include "hsd_native.h"
#include "gx_ring_limit.h"
#include "port/melee_ab.h"


void __PortGXFifoOverflow(void);
uint8_t* __PortGXFifoPtr;
uint8_t* __PortGXFifoLimit;
int __PortGXFifoBatch = 1;
uint32_t __PortGXFifoOverflowSerial;

extern size_t gxglue_consume(const uint8_t* data, size_t len); /* gx_glue.cpp: the front end (vgx::ProcessStream) */
extern void gxglue_fatal(const char* msg);
/* The threaded pipeline (gx_glue.cpp; MELEE_VGX_THREADS): the front end runs on its own thread. The game writes into one of two segments, publishes
 * pieces of it (CHUNK bytes at a time, and at every flush) and never waits for the parser except to reuse a segment. */
extern int gxglue_threaded(void);
extern uint8_t* gxglue_pipe_segment(int i);
extern uint32_t gxglue_pipe_segment_size(void);
extern void gxglue_pipe_acquire(int seg);
extern void gxglue_pipe_publish(int seg, uint32_t from, uint32_t to);
extern void gxglue_pipe_flushed(void);
extern void gxglue_pipe_reset(void);

#define STAGING_SIZE (4u << 20)
#define SLACK 64u

static struct __GXFifoObj* CPUFifo;
static struct __GXFifoObj* GPFifo;
static int sLinked;
static int sInFlush;
static int sDlWrap;      /* the display list being recorded overflowed its buffer */
static int sRedirected;
static uint8_t* sStaging;
static uint8_t* sLinkedPtr; /* where writing into the staging buffer continues while the CPU FIFO is elsewhere */
static uint8_t sSink[256];
/* hsdnative (hsd_native.h): Phase 1 captures state runs into sRecBuf; Phase 2 captures MObj misses into sScratchBuf and emits 0x5C packets into sNativeSeg[2] */
static int sRec, sRecOver;
static uint8_t *sRecSavePtr, *sRecSaveLimit;
static uint8_t sRecDrop;
static int sScratch, sScratchOver;
static uint8_t *sScratchBuf, *sScratchSavePtr, *sScratchSaveLimit;
static GxRingLimit sNativeRing;      /* MELEE_HSDN_SEG_KIB */
static uint32_t sNativePldw;         /* MELEE_HSDN_PLDW: lines of the next packet's place fetched for writing while the game works out what goes there */
static uint32_t sNativePicBytes, sNativeSwitches;
static uint8_t* sNativeSeg[2];
static uint32_t sNativePos[2];
static uint32_t sNativeEpoch = 1;           /* threaded: +1 at every segment change (draw_prep.c: a token may only name a packet of the segment it is written in) */
static void (*sNativeSegHook)(int seg);     /* told before the packets of a segment are written over */
static uint32_t sNextBufHandle = 1, sNextMobjHandle = 1;
static void hsdn_picture(void);
extern void gxglue_hsdn_set_segments(uint8_t* s0, uint8_t* s1);
static uint8_t *sRedirSavePtr, *sRedirSaveLimit;
static u32 sOverflowCount;
static GXBreakPtCallback sBreakCB;
#define CHUNK (4u << 10)        /* threaded: the most written between two publications */
static int sThreaded;           /* the staging buffer is a pair of segments owned by the glue */
static int sSeg;                /* the segment being written */
static uint32_t sSegSize, sPub; /* its size; how much of it is published */
static uint32_t sHsdnPubPkts;   /* HSDN 0x5C packets emitted since last pipe_publish() */
static uint32_t sHsdnPubBytes;  /* sNativeSeg bytes allocated since last pipe_publish() */
static uint32_t sHsdnLastEmitPos; /* non-threaded: byte offset in sStaging after last 0x5C token */
static OSThread* sGXThread;
void* __GXCurrentBP;

static int in_sink(const uint8_t* p) { return p >= sSink && p < sSink + sizeof sSink; }

/* ---- the register shadow (MELEE_GX_SHADOW, gx_shadow.h) ------------------------------------------------------------------------------ */
extern uint32_t gxglue_dl_state_seen(void);     /* gx_glue.cpp: display lists the front end found writing registers */
extern void gxglue_log_line(const char* line);
extern void gxglue_array_le_forget(void);
uint8_t __PortGXShLive;
uint8_t __PortGXNativeXfLive;
static int sNativeXf = -1;                      /* MELEE_GX_NATIVE_XF: 1 native-LE 0x5D XF packets on LE hosts, 0 legacy BE 0x10 */
static uint8_t sShDrop;                         /* mode 1: a write found identical is left out (mode 2 counts and writes it all the same) */
static uint8_t sShStats;                        /* counters for the "fecut:" log line: modes 2/3, or MELEE_GX_SHADOW_STATS=1 (they cost 3-4 stores per write) */
static uint8_t sShVerify;                       /* mode 3: in front of each write mode 1 would leave out, the probe the front end checks (GxDedupProbe: XF 0x0C00 what, 0x0C01 value) */
static int sShMode = -1;                        /* MELEE_GX_SHADOW: 0 off, 1 on, 2 dry run, 3 verify; -1 not read yet */
static int sShDl;                               /* MELEE_GX_SHADOW_DL=1, or a list that writes registers exists: every list call forgets everything */
static int sShPic = 1;                          /* MELEE_GX_SHADOW_PICTURE: forget everything at a display copy */
static uint32_t sShSeen0;
PortGxDdShadow __PortGXSh;
#define sSh __PortGXSh
uint8_t __PortGXShFast;
static uint32_t sXm[0x600];                     /* matrix memory words (XF 0x0000..0x05FF), valid while their tag is sXmGen */
static uint16_t sXmTag[0x600];
static uint32_t sXmGen = 1;
enum { SH_BP, SH_CP, SH_XF, SH_XM, SH_N };
static uint32_t sShW[SH_N], sShSame[SH_N];      /* the line's window: writes judged / found identical, by class */
static uint32_t sShBytes, sShPics, sShForgetList, sShForgetPic;
#if defined(PORT_GX_CENSUS)
static void sh_census(int cls, uint32_t key, int same);
#define SH_CENSUS(c, k, s) do { if (sShCensus) sh_census((c), (k), (s)); } while (0)
static int sShCensus;
#else
#define SH_CENSUS(c, k, s) ((void) 0)
#endif

static void native_xf_live(void) {
    __PortGXNativeXfLive = (uint8_t) (sNativeXf > 0 && sLinked && sStaging && !sRedirected && !sRec && !sScratch);
}
static void native_xf_init(void) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    const char* e = getenv("MELEE_GX_NATIVE_XF");
    sNativeXf = (e && *e) ? (atoi(e) != 0) : 1;
#else
    sNativeXf = 0;
#endif
    native_xf_live();
}
static void sh_live(void) {
    __PortGXShLive = (uint8_t) (sShMode > 0 && sLinked && sStaging && !sRedirected && !sScratch);
    __PortGXShFast = (uint8_t) (__PortGXShLive && sShDrop && !sShStats
#if defined(PORT_GX_CENSUS)
                                && !sShCensus
#endif
                                );
    native_xf_live();
}
static void sh_forget_all(void) {
    if (sShMode <= 0) return;
    PortGxDdBump(&sSh, PORT_GXDD_BUMP_ALL);
    gxglue_array_le_forget();
    if (++sXmGen > 0xFFFFu) { memset(sXmTag, 0, sizeof sXmTag); sXmGen = 1; }
}
static void sh_init(void) {
    const char* e = getenv("MELEE_GX_SHADOW");
    sShMode = (e && *e) ? atoi(e) : 1;   /* on by default: host pictures byte-identical (reports/p1-fecut.md) */
    if (sShMode < 0 || sShMode > 3) sShMode = 0;
    sShDrop = (uint8_t) (sShMode == 1);
    sShVerify = (uint8_t) (sShMode == 3);
    e = getenv("MELEE_GX_SHADOW_STATS");
    sShStats = (uint8_t) (sShMode >= 2 || (e && *e && atoi(e) != 0));
    e = getenv("MELEE_GX_SHADOW_DL");
    sShDl = (e && *e) ? (atoi(e) != 0) : 0;
    e = getenv("MELEE_GX_SHADOW_PICTURE");
    sShPic = (e && *e) ? (atoi(e) != 0) : 1;
#if defined(PORT_GX_CENSUS)
    e = getenv("MELEE_GX_SHADOW_CENSUS");
    sShCensus = (e && *e) ? atoi(e) : 0;
    if (sShCensus && sShMode == 0) sShMode = 2;
#endif
    PortGxDdInit(&sSh);
    memset(sXmTag, 0, sizeof sXmTag);
    sXmGen = 1;
    sShSeen0 = gxglue_dl_state_seen();
    sh_live();
    if (sShMode) {
        char line[200];
        snprintf(line, sizeof line, "fecut: GX register shadow on (MELEE_GX_SHADOW=%d, lists %s, display copy %s)", sShMode, sShDl ? "forget all" : "geometry only", sShPic ? "forgets" : "keeps");
        gxglue_log_line(line);
    }
}
static void sh_probe(uint32_t what, const uint32_t* w, uint32_t n) {
    uint32_t i;
    __PortGXFifo_op_u32_u32(0x10, 0x0C00u, what);
    for (i = 0; i < n; ++i) __PortGXFifo_op_u32_u32(0x10, 0x0C01u, w[i]);
}
/* the shadow's decisions, one per register write (gx_shadow.h's wrappers call them while __PortGXShLive); 1: leave the write out */
int __PortGXShBp(uint32_t rv) {
    const int same = PortGxDdBp(&sSh, rv);
    if (sShStats) ++sShW[SH_BP];
    SH_CENSUS(SH_BP, rv >> 24, same);
    if (!same) return 0;
    if (sShStats) { ++sShSame[SH_BP]; sShBytes += 5; }
    if (sShVerify) { sh_probe(rv >> 24, &rv, 1); return 0; }
    return sShDrop;
}
int __PortGXShCp(uint32_t reg, uint32_t v) {
    const int same = PortGxDdCp(&sSh, reg, v);
    if (sShStats) ++sShW[SH_CP];
    SH_CENSUS(SH_CP, reg & 0xFFu, same);
    if (!same) return 0;
    if (sShStats) { ++sShSame[SH_CP]; sShBytes += 6; }
    if (sShVerify) { sh_probe((1u << 24) | (reg & 0xFFu), &v, 1); return 0; }
    return sShDrop;
}
int __PortGXShXf(uint32_t addr, uint32_t v) {
    const int same = PortGxDdXf(&sSh, addr, 1, &v);
    if (sShStats) ++sShW[SH_XF];
    SH_CENSUS(SH_XF, addr - 0x1000u, same);
    if (!same) return 0;
    if (sShStats) { ++sShSame[SH_XF]; sShBytes += 9; }
    if (sShVerify) { sh_probe((2u << 24) | addr, &v, 1); return 0; }
    return sShDrop;
}
int __PortGXShXm(uint32_t hdr, const float* m, uint32_t n, int skip3) {
    const uint32_t addr = hdr & 0xFFFFu;
    uint32_t w[16], i, j, same = 1;
    if (n > 16 || addr + n > 0x600u) return 0;
    if (skip3) { for (i = 0, j = 0; j < n; ++i) if ((i & 3) != 3) memcpy(&w[j++], &m[i], 4); }
    else memcpy(w, m, n * 4);
    for (i = 0; i < n; ++i)
        if (sXmTag[addr + i] != sXmGen || sXm[addr + i] != w[i]) { same = 0; break; }
    if (sShStats) ++sShW[SH_XM];
    SH_CENSUS(SH_XM, addr >> 2, same);
    if (same) {
        if (sShStats) { ++sShSame[SH_XM]; sShBytes += 5 + 4 * n; }
        if (sShVerify) { sh_probe((3u << 24) | (n << 16) | addr, w, n); return 0; }
        return sShDrop;
    }
    for (i = 0; i < n; ++i) { sXm[addr + i] = w[i]; sXmTag[addr + i] = (uint16_t) sXmGen; }
    return 0;
}
void __PortGXShXmForget(void) {
    if (sShMode <= 0) return;
    if (++sXmGen > 0xFFFFu) { memset(sXmTag, 0, sizeof sXmTag); sXmGen = 1; }
}
/* the display lists the front end proved state-free (it called one and no register changed): a small table by list address, filled by the front end's thread
   (port_gx_sh_dl_free), emptied by the game thread when the memory is written (gxglue_notify_write -> __PortGXShDlWrite). A write that races a mark is caught by
   sDlGen (read by the front end before the call, compared at the mark). Anything not in the table: the list may write registers, everything is forgotten. */
#define SH_DLN 2048   /* two ways: slot and slot ^ 1 (about 600 lists are called in a picture) */
static const void* volatile sDlP[SH_DLN];
static volatile uint32_t sDlSz[SH_DLN];
static volatile uint32_t sDlGen;
static uint32_t sDlMarks, sDlRejected, sDlCalls, sDlClears;   /* (for the log line) */
static uintptr_t sDlLo = (uintptr_t) -1, sDlHi;     /* the marked lists' bounding range: a write outside it clears nothing */
static unsigned sh_dl_slot(const void* p) { return (unsigned) ((((uintptr_t) p >> 4) * 2654435761u) >> 7) & (SH_DLN - 1); }
uint32_t port_gx_sh_dl_gen(void) { return __atomic_load_n(&sDlGen, __ATOMIC_ACQUIRE); }
void port_gx_sh_dl_free(const void* list, uint32_t nbytes, uint32_t gen) {
    unsigned i = sh_dl_slot(list);
    if (sShMode <= 0) return;
    if (__atomic_load_n(&sDlGen, __ATOMIC_ACQUIRE) != gen) { ++sDlRejected; return; }
    if (__atomic_load_n(&sDlP[i], __ATOMIC_RELAXED) == list && sDlSz[i] == nbytes) return;       /* (already marked) */
    if (__atomic_load_n(&sDlP[i ^ 1], __ATOMIC_RELAXED) == list && sDlSz[i ^ 1] == nbytes) return;
    if (__atomic_load_n(&sDlP[i], __ATOMIC_RELAXED) && !__atomic_load_n(&sDlP[i ^ 1], __ATOMIC_RELAXED)) i ^= 1;   /* (a free way first) */
    ++sDlMarks;
    __atomic_store_n(&sDlSz[i], nbytes, __ATOMIC_RELAXED);
    __atomic_store_n(&sDlP[i], list, __ATOMIC_RELEASE);
    if ((uintptr_t) list < sDlLo) sDlLo = (uintptr_t) list;
    if ((uintptr_t) list + nbytes > sDlHi) sDlHi = (uintptr_t) list + nbytes;
    if (__atomic_load_n(&sDlGen, __ATOMIC_ACQUIRE) != gen) __atomic_store_n(&sDlP[i], (const void*) 0, __ATOMIC_RELEASE);   /* (a write came in meanwhile) */
}
void __PortGXShDlWrite(const void* p, size_t n) {   /* game thread: memory that may hold a marked list is written or freed */
    unsigned i;
    const uintptr_t a = (uintptr_t) p, b = a + n;
    __atomic_add_fetch(&sDlGen, 1, __ATOMIC_ACQ_REL);
    if (b <= sDlLo || a >= sDlHi) return;
    for (i = 0; i < SH_DLN; ++i) {
        const uintptr_t q = (uintptr_t) sDlP[i];
        if (q && q < b && q + sDlSz[i] > a) { __atomic_store_n(&sDlP[i], (const void*) 0, __ATOMIC_RELEASE); ++sDlClears; }
    }
}
void __PortGXShListCall(const void* list, uint32_t nbytes) {
    const unsigned i = sh_dl_slot(list);
    if (sShMode <= 0) return;
    ++sDlCalls;
    if (!sShDl && ((__atomic_load_n(&sDlP[i], __ATOMIC_ACQUIRE) == list && sDlSz[i] == nbytes) ||
                   (__atomic_load_n(&sDlP[i ^ 1], __ATOMIC_ACQUIRE) == list && sDlSz[i ^ 1] == nbytes))) return;   /* proven state-free */
    sh_forget_all();
    ++sShForgetList;
}
void __PortGXShList(int recording) {
    if (sShMode <= 0) return;
    if (recording) { sShDl = 1; sh_forget_all(); return; }   /* (lists the game records may write anything: from now on every list call forgets) */
    if (sShDl) { sh_forget_all(); ++sShForgetList; }
}
void __PortGXShInitDone(void) {
    if (sShMode < 0) return;
    sh_forget_all();
    sh_live();
}
/* The native packets' two segments (gx_ring_limit.h): the switches, re-read when an A/B arm changes them, and one log line every 600 pictures. */
static void native_ring_knobs(void) {
    static unsigned gen;
    const char* e;
    if (!melee_ab_changed(&gen)) return;
    e = getenv("MELEE_HSDN_SEG_KIB");
    gx_ring_set(&sNativeRing, HSDN_NATIVE_SEG_SIZE, (e && *e) ? atoi(e) : 0);
    e = getenv("MELEE_HSDN_PLDW");
    sNativePldw = (e && *e && atoi(e) > 0) ? (atoi(e) > 32 ? 32u : (uint32_t) atoi(e)) : 0u;
}
static void native_ring_picture(void) {
    if (!sNativeSeg[0]) return;
    native_ring_knobs();
    gx_ring_picture(&sNativeRing, sNativePicBytes);
#ifndef MELEE_VITA_RELEASE
    {
        static uint32_t pics, sum, top;
        sum += sNativePicBytes >> 4;
        if (sNativePicBytes > top) top = sNativePicBytes;
        if (++pics >= 600) {
            char line[160];
            snprintf(line, sizeof line, "[MEM] native packets: %u KiB a picture (most %u), segment limit %u KiB, %u segment switches in %u pictures", (unsigned) (sum / pics >> 6),
                     (unsigned) (top >> 10), (unsigned) (sNativeRing.limit >> 10), (unsigned) sNativeSwitches, (unsigned) pics);
            gxglue_log_line(line);
            pics = sum = top = sNativeSwitches = 0;
        }
    }
#endif
    sNativePicBytes = 0;
}

/* a display copy: the picture ends. The tripwire (a list that writes registers: the game's lists are taken as geometry only), the picture's forgetting, the log line */
static void sh_picture(void) {
    hsdn_picture();
    native_ring_picture();
    if (sShMode <= 0) return;
    if (!sShDl && gxglue_dl_state_seen() != sShSeen0) {
        char line[200];
        sShDl = 1;
        sh_forget_all();
        snprintf(line, sizeof line, "fecut: the front end found a display list that writes registers: the shadow forgets everything at each list call from now on");
        gxglue_log_line(line);
    }
    if (sShPic) { sh_forget_all(); ++sShForgetPic; }
    if (!sShStats) { sShPics = 0; return; }   /* (no counters kept: nothing to say) */
    if (++sShPics >= 300) {
        char line[400];
        const uint32_t p = sShPics;
        snprintf(line, sizeof line, "fecut: shadow (%s) per picture over %u: BP %u of %u left out, CP %u of %u, XF reg %u of %u, matrix loads %u of %u; %u bytes %s a picture; forgot %u at lists (%u list calls, marks %u, rejected %u, cleared %u), %u at copies",
                 sShDrop ? "on" : sShVerify ? "verify" : "dry run", p, sShSame[SH_BP] / p, sShW[SH_BP] / p, sShSame[SH_CP] / p, sShW[SH_CP] / p, sShSame[SH_XF] / p, sShW[SH_XF] / p, sShSame[SH_XM] / p, sShW[SH_XM] / p,
                 sShBytes / p, sShDrop ? "saved" : "counted", sShForgetList, sDlCalls, sDlMarks, sDlRejected, sDlClears, sShForgetPic);
        gxglue_log_line(line);
        memset(sShW, 0, sizeof sShW); memset(sShSame, 0, sizeof sShSame);
        sShBytes = 0; sShPics = 0; sShForgetList = 0; sShForgetPic = 0;
    }
}

static void set_limit_t(void) {
    uint32_t end = sSegSize - SLACK, lim = sPub + CHUNK;
    if (lim > end) lim = end;
    __PortGXFifoLimit = sStaging + lim;
}

static void bind(void) {
    if (sLinked) {
        if (!sStaging) {
            sThreaded = gxglue_threaded();
            if (sThreaded) {
                sSegSize = gxglue_pipe_segment_size();
                sSeg = 0;
                sPub = 0;
                gxglue_pipe_acquire(0);
                sNativePos[0] = 0;
                sStaging = gxglue_pipe_segment(0);
            } else {
                sStaging = (uint8_t*) malloc(STAGING_SIZE);
            }
            if (!sStaging) gxglue_fatal("gx: no memory for the staging FIFO");
            sLinkedPtr = sStaging;
        }
        if (sThreaded) {
            if (__PortGXFifoPtr < sStaging || __PortGXFifoPtr >= sStaging + sSegSize) __PortGXFifoPtr = sLinkedPtr;
            set_limit_t();
        } else {
            if (__PortGXFifoPtr < sStaging || __PortGXFifoPtr >= sStaging + STAGING_SIZE) __PortGXFifoPtr = sLinkedPtr;
            __PortGXFifoLimit = sStaging + STAGING_SIZE - SLACK;
        }
    } else if (CPUFifo) {
        __PortGXFifoPtr = (uint8_t*) CPUFifo->wrPtr;
        __PortGXFifoLimit = CPUFifo->top;
    } else {
        __PortGXFifoPtr = sSink;
        __PortGXFifoLimit = sSink + sizeof sSink - 16;
    }
    if (sShMode >= 0) { sh_forget_all(); sh_live(); }   /* (the FIFO writes somewhere else, or back: the stream the shadow described is not this one) */
}

static void sync_cpu_wrptr(void) {
    if (!sLinked && CPUFifo && !in_sink(__PortGXFifoPtr)) {
        CPUFifo->wrPtr = __PortGXFifoPtr;
        CPUFifo->count = (s32) (__PortGXFifoPtr - CPUFifo->base);
    }
}

static int link_check(void) {
    return CPUFifo && GPFifo && (CPUFifo == GPFifo || (CPUFifo->base == GPFifo->base && CPUFifo->top == GPFifo->top));
}

/* ---- draining ---------------------------------------------------------------------------------------------------- */
/* threaded: hand the bytes written since the last publication to the front end's thread */
static void pipe_publish(void) {
    uint32_t end = (uint32_t) (__PortGXFifoPtr - sStaging);
    if (end > sPub) {
        __atomic_thread_fence(__ATOMIC_RELEASE);
        gxglue_pipe_publish(sSeg, sPub, end);
        sPub = end;
    }
    sHsdnPubPkts = 0;
    sHsdnPubBytes = 0;
}

/* threaded: the segment is full (what it holds is published): go on in the other one, once the front end is done with it */
static void pipe_switch(void) {
    int n = sSeg ^ 1;
    if (sNativeSegHook) sNativeSegHook(n);
    gxglue_pipe_acquire(n);
    sNativePos[n] = 0;
    if (++sNativeEpoch == 0u) sNativeEpoch = 1u;
    sSeg = n;
    sStaging = gxglue_pipe_segment(n);
    sPub = 0;
    sHsdnPubPkts = 0;
    sHsdnPubBytes = 0;
    __PortGXFifoPtr = sStaging;
}

/* A marker in the stream (BP 0xFF, vgx's port-only ordered metadata): the front end sees it between the same two commands as the game
 * wrote it, on whichever thread it runs. 0: not written (no linked FIFO to write it into): the caller does it out of band. */
int __PortGXFifoMarker(uint32_t kind, uint32_t payload) {
    uint32_t w = 0xFF000000u | ((payload & 0xFFFFu) << 8) | (kind & 0xFFu);
    uint8_t* p;
    if (!sLinked || sRedirected || sRec || !sStaging || sInFlush) return 0;
    p = __PortGXFifoPtr;
    p[0] = 0x61;
    p[1] = (uint8_t) (w >> 24); p[2] = (uint8_t) (w >> 16); p[3] = (uint8_t) (w >> 8); p[4] = (uint8_t) w;
    __PortGXFifoPtr = p + 5;
    if (__PortGXFifoPtr >= __PortGXFifoLimit) __PortGXFifoOverflow();
    return 1;
}

/* The platform's say about the picture a display copy finishes (gxglue_set_copy_hook): GXCopyDisp calls this before it writes the copy. */
void (*__PortGXCopyHook)(void);
extern void melee_hitch_copy(void) __attribute__((weak));   /* vgx_prewarm.cpp: the hitch report counts the pictures */
void __PortGXFifoCopyHook(void) { sh_picture(); if (melee_hitch_copy) melee_hitch_copy(); if (__PortGXCopyHook) __PortGXCopyHook(); }

void __PortGXFifoFlush(void) {
    size_t len, used, done = 0;
    if (!sLinked || !sStaging || sInFlush) return;
    if (sRedirected || sRec || sScratch) return;
    if (sThreaded) {
        sInFlush = 1;
        pipe_publish();
        set_limit_t();
        gxglue_pipe_flushed();   /* (lockstep: waits for the front end and runs the interrupts the stream raised) */
        sInFlush = 0;
        return;
    }
    sInFlush = 1;
    len = (size_t) (__PortGXFifoPtr - sStaging);
    while (done < len) {
        used = gxglue_consume(sStaging + done, len - done);
        if (!used) break;
        done += used;
    }
    if (done < len) memmove(sStaging, sStaging + done, len - done);
    if (done >= (size_t) sHsdnLastEmitPos) {
        sNativePos[0] = 0;
        sHsdnLastEmitPos = 0;
    } else {
        sHsdnLastEmitPos -= (uint32_t) done;
    }
    sHsdnPubPkts = 0;
    sHsdnPubBytes = 0;
    __PortGXFifoPtr = sStaging + (len - done);
    sInFlush = 0;
}

void __PortGXFifoOverflow(void) {
    ++__PortGXFifoOverflowSerial;
    if (sRec) {   /* (hsdnative: the capture buffer is full; the end of the capture says so) */
        sRecOver = 1;
        __PortGXFifoPtr = sSink;
        __PortGXFifoLimit = sSink + sizeof sSink - 16;
        return;
    }
    if (sScratch) {
        sScratchOver = 1;
        __PortGXFifoPtr = sSink;
        __PortGXFifoLimit = sSink + sizeof sSink - 16;
        return;
    }
    if (sLinked) {
        size_t before;
        if (sThreaded) {
            pipe_publish();
            if ((size_t) (__PortGXFifoPtr - sStaging) + 5u > sSegSize - SLACK) pipe_switch();
            set_limit_t();
            return;
        }
        before = (size_t) (__PortGXFifoPtr - sStaging);
        __PortGXFifoFlush();
        if ((size_t) (__PortGXFifoPtr - sStaging) >= before) gxglue_fatal("gx: a command larger than the staging FIFO");
        return;
    }
    if (in_sink(__PortGXFifoPtr)) { /* already discarding */
        __PortGXFifoPtr = sSink;
        return;
    }
    /* display list overflow: remember it and discard the rest */
    sDlWrap = 1;
    if (CPUFifo) CPUFifo->wrPtr = CPUFifo->top;
    __PortGXFifoPtr = sSink;
    __PortGXFifoLimit = sSink + sizeof sSink - 16;
}

int __PortGXFifoOverflowed(void) { return sDlWrap; }

void __PortGXFifoWriteBytes(const void* src, uint32_t n) {
    const uint8_t* s = (const uint8_t*) src;
    while (n) {
        size_t room = __PortGXFifoLimit > __PortGXFifoPtr ? (size_t) (__PortGXFifoLimit - __PortGXFifoPtr) : 0, k;
        if (!room) { __PortGXFifoOverflow(); continue; }
        k = n < room ? n : room;
        memcpy(__PortGXFifoPtr, s, k);
        __PortGXFifoPtr += k; s += k; n -= (uint32_t) k;
        if (__PortGXFifoPtr >= __PortGXFifoLimit) __PortGXFifoOverflow();
    }
}

/* ---- the GC FIFO API --------------------------------------------------------------------------------------------- */
void __GXFifoInit(void) {
    CPUFifo = GPFifo = NULL;
    sLinked = 0;
    sh_init();
    native_xf_init();
    sGXThread = OSGetCurrentThread();
}

void GXInitFifoBase(GXFifoObj* fifo, void* base, u32 size) {
    struct __GXFifoObj* f = (struct __GXFifoObj*) fifo;
    f->base = (u8*) base;
    f->top = (u8*) base + size - 4;
    f->size = size;
    f->count = 0;
    GXInitFifoLimits(fifo, size - 0x4000, (size >> 1) & ~0x1F);
    GXInitFifoPtrs(fifo, base, base);
}

void GXInitFifoPtrs(GXFifoObj* fifo, void* readPtr, void* writePtr) {
    struct __GXFifoObj* f = (struct __GXFifoObj*) fifo;
    f->rdPtr = readPtr;
    f->wrPtr = writePtr;
    f->count = (s32) ((u8*) writePtr - (u8*) readPtr);
    if (f->count < 0) f->count += f->size;
}

void GXInitFifoLimits(GXFifoObj* fifo, u32 hi, u32 lo) {
    struct __GXFifoObj* f = (struct __GXFifoObj*) fifo;
    f->hiWatermark = hi;
    f->loWatermark = lo;
}

void GXSetCPUFifo(GXFifoObj* fifo) {
    int wasLinked;
    sync_cpu_wrptr();
    if (sLinked) sLinkedPtr = __PortGXFifoPtr;
    wasLinked = sLinked;
    CPUFifo = (struct __GXFifoObj*) fifo;
    sLinked = link_check();
    if (CPUFifo) { CPUFifo->bind_cpu = 1; CPUFifo->bind_gp = sLinked; }
    if (wasLinked && !sLinked) { /* what was written so far goes to the renderer before the list recording starts */
        sLinked = 1;
        __PortGXFifoFlush();
        sLinkedPtr = __PortGXFifoPtr;
        sLinked = 0;
    }
    if (!sLinked) sDlWrap = 0;
    bind();
}

void GXSetGPFifo(GXFifoObj* fifo) {
    if (sLinked) sLinkedPtr = __PortGXFifoPtr;
    GPFifo = (struct __GXFifoObj*) fifo;
    if (GPFifo) GPFifo->bind_gp = 1;
    sLinked = link_check();
    bind();
}

void __GXSaveCPUFifoAux(struct __GXFifoObj* f) {
    GXFlush(); /* pads with 32 bytes of zeros, as the hardware's write-gather flush does */
    if (!sLinked) {
        sync_cpu_wrptr();
        if (f == CPUFifo && !in_sink(__PortGXFifoPtr)) {
            /* the pipe only hands whole 32-byte lines to memory */
            u32 len = (u32) (__PortGXFifoPtr - f->base) & ~31u;
            f->wrPtr = f->base + len;
            f->count = (s32) len;
        }
    } else {
        f->count = 0;
    }
}

void GXSaveCPUFifo(GXFifoObj* fifo) { __GXSaveCPUFifoAux((struct __GXFifoObj*) fifo); }
void GXSaveGPFifo(GXFifoObj* fifo) { (void) fifo; }

void GXGetGPStatus(GXBool* overhi, GXBool* underlow, GXBool* readIdle, GXBool* cmdIdle, GXBool* brkpt) {
    __PortGXFifoFlush();
    *overhi = 0; *underlow = 1; *readIdle = 1; *cmdIdle = 1; *brkpt = 0;
}

void GXGetFifoStatus(GXFifoObj* fifo, GXBool* overhi, GXBool* underflow, u32* fifoCount, GXBool* cpuWrite, GXBool* gpRead, GXBool* fifowrap) {
    struct __GXFifoObj* f = (struct __GXFifoObj*) fifo;
    if (f == CPUFifo) sync_cpu_wrptr();
    *overhi = 0; *underflow = 1;
    *fifoCount = f->count < 0 ? 0 : (u32) f->count;
    *cpuWrite = (CPUFifo == f);
    *gpRead = (GPFifo == f);
    *fifowrap = (f == CPUFifo && !sLinked) ? sDlWrap : 0;
}

void GXGetFifoPtrs(GXFifoObj* fifo, void** readPtr, void** writePtr) {
    struct __GXFifoObj* f = (struct __GXFifoObj*) fifo;
    if (f == CPUFifo) sync_cpu_wrptr();
    *readPtr = f->rdPtr;
    *writePtr = f->wrPtr;
}
void* GXGetFifoBase(GXFifoObj* fifo) { return ((struct __GXFifoObj*) fifo)->base; }
u32 GXGetFifoSize(GXFifoObj* fifo) { return ((struct __GXFifoObj*) fifo)->size; }
void GXGetFifoLimits(GXFifoObj* fifo, u32* hi, u32* lo) {
    *hi = ((struct __GXFifoObj*) fifo)->hiWatermark;
    *lo = ((struct __GXFifoObj*) fifo)->loWatermark;
}
GXBreakPtCallback GXSetBreakPtCallback(GXBreakPtCallback cb) { GXBreakPtCallback o = sBreakCB; sBreakCB = cb; return o; }
void GXEnableBreakPt(void* p) { __GXCurrentBP = p; }
void GXDisableBreakPt(void) { __GXCurrentBP = NULL; }
OSThread* GXSetCurrentGXThread(void) { OSThread* p = sGXThread; sGXThread = OSGetCurrentThread(); return p; }
OSThread* GXGetCurrentGXThread(void) { return sGXThread; }
GXFifoObj* GXGetCPUFifo(void) { return (GXFifoObj*) CPUFifo; }
GXFifoObj* GXGetGPFifo(void) { return (GXFifoObj*) GPFifo; }
u32 GXGetOverflowCount(void) { return sOverflowCount; }
u32 GXResetOverflowCount(void) { u32 o = sOverflowCount; sOverflowCount = 0; return o; }
void __GXInsaneWatermark(void) {}
void __GXCleanGPFifo(void) {
    sh_forget_all();   /* (what was written and not yet parsed is thrown away: the shadow described it) */
    /* the SDK rewinds the GP FIFO and throws away what is queued (GXAbortFrame): here the unparsed tail */
    if (sStaging && sLinked) {
        __PortGXFifoPtr = sThreaded ? sStaging + sPub : sStaging;   /* (threaded: what was published is the front end's already) */
        if (sThreaded) { sHsdnPubPkts = 0; sHsdnPubBytes = 0; set_limit_t(); gxglue_pipe_reset(); }   /* (the front end may hold the head of a command cut at the last chunk's end) */
        else { sNativePos[0] = 0; sHsdnLastEmitPos = 0; }
    }
}

/* GXRedirectWriteGatherPipe(ptr): the pipe's stores land at ptr until GXRestoreWriteGatherPipe. */
volatile void* GXRedirectWriteGatherPipe(void* ptr) {
    GXFlush();
    if (sLinked) { sLinkedPtr = __PortGXFifoPtr; }
    sRedirSavePtr = __PortGXFifoPtr; sRedirSaveLimit = __PortGXFifoLimit;
    sRedirected = 1;
    sh_forget_all();
    sh_live();
    __PortGXFifoPtr = (uint8_t*) ptr;
    __PortGXFifoLimit = (uint8_t*) ptr + (16u << 20);
    return (volatile void*) GXFIFO_ADDR;
}
void GXRestoreWriteGatherPipe(void) {
    int i;
    for (i = 0; i < 31; i++) GX_WRITE_U8(0);
    sRedirected = 0;
    sh_forget_all();
    sh_live();
    __PortGXFifoPtr = sRedirSavePtr;
    __PortGXFifoLimit = sRedirSaveLimit;
}

#if defined(PORT_GX_CENSUS)
/* ---- host only (-DPORT_GX_CENSUS, MELEE_GX_SHADOW_CENSUS=1): who writes the repeats. Each judged write is counted by (class, register, the call chain above
 * it: return addresses of the SDK function and of its callers, resolved with addr2line against the binary), and the table is printed at exit. */
#include <execinfo.h>
struct ShRow { uint32_t cls, key; void* bt[4]; uint32_t w, same; };
static struct ShRow sShRows[8192];
static uint32_t sShRowN, sShRowLost;
static void sh_census_dump(void) {
    static const char* const cn[SH_N] = {"BP", "CP", "XF-reg", "XF-mtx"};
    uint32_t i, j, order[8192], n = 0;
    uint64_t tw[SH_N] = {0}, ts[SH_N] = {0};
    for (i = 0; i < 8192; ++i) { if (!sShRows[i].w) continue; tw[sShRows[i].cls] += sShRows[i].w; ts[sShRows[i].cls] += sShRows[i].same; order[n++] = i; }
    for (i = 0; i < SH_N; ++i) fprintf(stderr, "shcensus: total %s judged %llu, identical %llu\n", cn[i], (unsigned long long) tw[i], (unsigned long long) ts[i]);
    for (i = 1; i < n; ++i) { uint32_t o = order[i]; for (j = i; j > 0 && sShRows[order[j - 1]].same < sShRows[o].same; --j) order[j] = order[j - 1]; order[j] = o; }
    for (i = 0; i < n && i < 3000; ++i) {
        const struct ShRow* r = &sShRows[order[i]];
        fprintf(stderr, "shcensus: %s key=%03X identical %u of %u at %p %p %p %p\n", cn[r->cls], r->key, r->same, r->w, r->bt[0], r->bt[1], r->bt[2], r->bt[3]);
    }
    if (sShRowLost) fprintf(stderr, "shcensus: %u judged writes did not fit the table\n", sShRowLost);
}
static void sh_census(int cls, uint32_t key, int same) {
    void* bt[6];
    uint32_t h, k;
    static int armed;
    if (!armed) { armed = 1; atexit(sh_census_dump); }
    if (backtrace(bt, 6) < 6) return;
    h = (uint32_t) cls * 2654435761u ^ key * 40503u ^ (uint32_t) (uintptr_t) bt[1] * 2246822519u ^ (uint32_t) (uintptr_t) bt[2] * 3266489917u ^ (uint32_t) (uintptr_t) bt[3] * 668265263u ^ (uint32_t) (uintptr_t) bt[4];
    for (k = 0; k < 32; ++k, ++h) {
        struct ShRow* r = &sShRows[h & 8191u];
        if (r->w == 0) {
            r->cls = (uint32_t) cls; r->key = key; r->bt[0] = bt[1]; r->bt[1] = bt[2]; r->bt[2] = bt[3]; r->bt[3] = bt[4];
            ++sShRowN;
        } else if (!(r->cls == (uint32_t) cls && r->key == key && r->bt[0] == bt[1] && r->bt[1] == bt[2] && r->bt[2] == bt[3] && r->bt[3] == bt[4])) continue;
        ++r->w;
        if (same) ++r->same;
        return;
    }
    ++sShRowLost;
}
#endif

/* ---- hsdnative: recorded state lists (hsd_native.h; switch MELEE_HSD_NATIVE, read once) ----------------------------------------------------
 * The game brackets the state a material writes (HSD_MObjSetup / HSD_MObjUnset) with __PortGXRecBegin / __PortGXRecEnd. Between them the FIFO
 * writes land in a capture buffer (the shadow keeps tracking, so it stays exact, but drops nothing: the list is self-contained). At the end the
 * bytes are looked up among the immutable variants already stored in a pool (first by the material's own last variant, then by content); a new
 * one is copied into the pool, padded to 32 bytes, announced with gxglue_notify_write. The stream then gets one CALL_DL of it (9 bytes) in place
 * of the bytes, in the same position: the front end's state-list cache replays a compiled delta instead of parsing every command. A capture that
 * holds anything but state commands, or a full pool, goes into the stream as it was captured. */
extern void gxglue_notify_write(const void* p, size_t n);
extern void gxglue_drain(void);
extern uint32_t gxglue_add_region(void* host, uint32_t size);
extern void gxglue_set_statelist_pool(const void* p, uint32_t n);
extern uint32_t port_host_to_phys(const void* p);
#define HSDN_CAP (16u << 10)
#define HSDN_POOL (1024u << 10)
#define HSDN_VAR 8192u
#define HSDN_KEYS 4096u
static uint8_t sRecBuf[HSDN_CAP + 256] __attribute__((aligned(32)));
static uint8_t sHsdnPool[HSDN_POOL] __attribute__((aligned(4096)));
static int sHsdnMode = -1;     /* 0 off, 1 on */
static int sHsdnOk;
static uint32_t sHsdnUsed;
struct HsdnVar { uint64_t h; uint32_t nb; uint32_t phys; uint8_t* p; };
static struct HsdnVar sHsdnVars[HSDN_VAR];
static uint32_t sHsdnNVars;
static uint16_t sHsdnIdx[HSDN_VAR * 2u];
struct HsdnKey { const void* key; const struct HsdnVar* v; uint32_t nnew, win, until; };
static uint32_t sHsdnPicAll, sHsdnResetAt, sHsdnWantReset, sHsdnResets;   /* pictures since the start (the windows below count in these) */
#define HSDN_MAXNEW 4u     /* a material that stores more new variants than this in HSDN_WIN pictures is animated: ...  */
#define HSDN_WIN 240u
#define HSDN_QUIET 900u    /* ... and its state goes into the stream as before (with the shadow's filtering) for this many pictures */
static struct HsdnKey sHsdnKeys[HSDN_KEYS];
static uint32_t sHsdnC[10];  /* captures, key hits, content hits, new variants, inline (not state / pool full), bytes captured, bytes in stream, calls */
static uint32_t sHsdnPics;
static uint32_t sHsdnDiff[0x10000];   /* (MELEE_HSD_NATIVE=2: which register differs between a material's last variant and the new one) */
static void hsdn_diff(const uint8_t* a, const uint8_t* b, uint32_t nb) {
    uint32_t i = 0;
    while (i < nb) {
        const uint8_t c = a[i];
        uint32_t len = 1;
        if (c != b[i]) { sHsdnDiff[0xFFFF]++; return; }
        if (c == 0x61) { len = 5; if (memcmp(a + i, b + i, 5)) sHsdnDiff[a[i + 1]]++; }
        else if (c == 0x08) { len = 6; if (memcmp(a + i, b + i, 6)) sHsdnDiff[0x100 + a[i + 1]]++; }
        else if (c == 0x10) { uint32_t k = (((uint32_t) a[i + 1] << 8 | a[i + 2]) & 0xFu) + 1u; len = 5 + 4 * k; if (memcmp(a + i, b + i, len)) sHsdnDiff[0x200 + (((uint32_t) a[i + 3] << 8 | a[i + 4]) & 0x1FFF)]++; }
        else if (c == 0x20 || c == 0x28 || c == 0x30 || c == 0x38) { len = 5; if (memcmp(a + i, b + i, 5)) sHsdnDiff[0x3000 + c]++; }
        i += len;
    }
}
enum { HC_CAP, HC_KEY, HC_CONT, HC_NEW, HC_INL, HC_BYTES, HC_STREAM, HC_FULL, HC_VOL };

static void hsdn_init(void) {
    const char* e = getenv("MELEE_HSD_NATIVE");
    char line[200];
    sHsdnMode = (e && *e) ? atoi(e) : 2;
    if (!sHsdnMode) return;
    if (sHsdnMode == 2) {
        sNativeSeg[0] = (uint8_t*) malloc(HSDN_NATIVE_SEG_SIZE);
        sNativeSeg[1] = (uint8_t*) malloc(HSDN_NATIVE_SEG_SIZE);
        if (!sNativeSeg[0] || !sNativeSeg[1]) {
            free(sNativeSeg[0]); free(sNativeSeg[1]);
            sNativeSeg[0] = sNativeSeg[1] = NULL;
            gxglue_log_line("hsdnative: Phase 2 out of memory: off");
            sHsdnMode = 0;
            return;
        }
        sNativePos[0] = sNativePos[1] = 0;
        gx_ring_set(&sNativeRing, HSDN_NATIVE_SEG_SIZE, 0);
        native_ring_knobs();
        gxglue_hsdn_set_segments(sNativeSeg[0], sNativeSeg[1]);
        sHsdnOk = 1;
        snprintf(line, sizeof line, "hsdnative: Phase 2 pre-resolved DrawRec bypass on (MELEE_HSD_NATIVE=2, 2x%u KiB ring)",
                 (unsigned) (HSDN_NATIVE_SEG_SIZE >> 10));
        gxglue_log_line(line);
        return;
    }
    if (sShVerify) { sHsdnMode = 0; return; }
    if (gxglue_add_region(sHsdnPool, sizeof sHsdnPool) == 0xFFFFFFFFu) { gxglue_log_line("hsdnative: no logical address space for the pool: off"); sHsdnMode = 0; return; }
    gxglue_set_statelist_pool(sHsdnPool, sizeof sHsdnPool);
    sHsdnOk = 1;
    snprintf(line, sizeof line, "hsdnative: material state lists on (MELEE_HSD_NATIVE=1, pool %u KiB)", (unsigned) (sizeof sHsdnPool >> 10));
    gxglue_log_line(line);
}
int __PortGXRecBegin(const void* key) {
    if (sHsdnMode < 0) hsdn_init();
    if (sHsdnMode != 1 || sRec || sScratch || !sLinked || !sStaging || sRedirected || sInFlush || !sHsdnOk) return 0;
    {
        const uint32_t ki = (uint32_t) (((uintptr_t) key >> 4) * 2654435761u) >> 20 & (HSDN_KEYS - 1u);
        if (sHsdnKeys[ki].key == key && sHsdnPicAll < sHsdnKeys[ki].until) { ++sHsdnC[HC_VOL]; return 0; }
    }
    sRecSavePtr = __PortGXFifoPtr; sRecSaveLimit = __PortGXFifoLimit;
    sRecDrop = sShDrop;   /* (the shadow decides and drops as it would in the stream: the list is that stream's bytes) */
    sRec = 1; sRecOver = 0;
    native_xf_live();
    __PortGXFifoPtr = sRecBuf;
    __PortGXFifoLimit = sRecBuf + HSDN_CAP;
    return 1;
}
/* are the n bytes only commands the front end's state lists take (BP, CP, XF registers and loads, indexed loads, NOPs)? */
static int hsdn_state_only(const uint8_t* p, uint32_t n) {
    const uint8_t* const end = p + n;
    while (p < end) {
        const uint8_t c = *p++;
        if (c == 0x00) continue;
        if (c == 0x61) { if (end - p < 4) return 0; p += 4; continue; }
        if (c == 0x08) { if (end - p < 5) return 0; p += 5; continue; }
        if (c == 0x10) {
            uint32_t k;
            if (end - p < 4) return 0;
            k = (((uint32_t) p[0] << 8 | p[1]) & 0xFu) + 1u;
            if ((uint32_t) (end - p) < 4u + k * 4u) return 0;
            p += 4u + k * 4u;
            continue;
        }
        if (c == 0x20 || c == 0x28 || c == 0x30 || c == 0x38) { if (end - p < 4) return 0; p += 4; continue; }
        return 0;
    }
    return 1;
}
static uint64_t hsdn_hash(const uint8_t* p, uint32_t nb) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ nb;
    uint32_t i;
    for (i = 0; i < nb; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 29;
    }
    return h;
}
void __PortGXRecEnd(const void* key) {
    uint8_t* const endp = __PortGXFifoPtr;
    const uint32_t n = (uint32_t) (endp - sRecBuf);
    const struct HsdnVar* v = NULL;
    uint32_t nb, ki;
    uint8_t call[9];
    __PortGXFifoPtr = sRecSavePtr; __PortGXFifoLimit = sRecSaveLimit;
    sShDrop = sRecDrop;
    sRec = 0;
    native_xf_live();
    if (sRecOver) gxglue_fatal("hsdnative: a material's state does not fit the capture buffer");
    if (!n) return;
    ++sHsdnC[HC_CAP];
    sHsdnC[HC_BYTES] += n;
    if (!hsdn_state_only(sRecBuf, n)) { ++sHsdnC[HC_INL]; __PortGXFifoWriteBytes(sRecBuf, n); sHsdnC[HC_STREAM] += n; return; }
    nb = (n + 31u) & ~31u;
    memset(sRecBuf + n, 0, nb - n);
    ki = (uint32_t) (((uintptr_t) key >> 4) * 2654435761u) >> 20 & (HSDN_KEYS - 1u);
    if (sHsdnKeys[ki].key == key && sHsdnKeys[ki].v && sHsdnKeys[ki].v->nb == nb && memcmp(sHsdnKeys[ki].v->p, sRecBuf, nb) == 0) {
        v = sHsdnKeys[ki].v;
        ++sHsdnC[HC_KEY];
    } else {
        const uint64_t h = hsdn_hash(sRecBuf, nb);
        if (sHsdnMode == 2 && sHsdnKeys[ki].key == key && sHsdnKeys[ki].v && sHsdnKeys[ki].v->nb == nb) hsdn_diff(sHsdnKeys[ki].v->p, sRecBuf, nb);
        else if (sHsdnMode == 2 && sHsdnKeys[ki].key == key) sHsdnDiff[0xFFFE]++;
        uint32_t i = (uint32_t) (h >> 40) & (HSDN_VAR * 2u - 1u);   /* the open table is the variants' index space doubled: see sHsdnIdx */
        for (;; i = (i + 1u) & (HSDN_VAR * 2u - 1u)) {
            const uint16_t x = sHsdnIdx[i];
            if (!x) break;
            if (sHsdnVars[x - 1u].h == h && sHsdnVars[x - 1u].nb == nb && memcmp(sHsdnVars[x - 1u].p, sRecBuf, nb) == 0) { v = &sHsdnVars[x - 1u]; ++sHsdnC[HC_CONT]; break; }
        }
        if (sHsdnKeys[ki].key != key) { sHsdnKeys[ki].key = key; sHsdnKeys[ki].v = NULL; sHsdnKeys[ki].nnew = 0; sHsdnKeys[ki].win = sHsdnPicAll; sHsdnKeys[ki].until = 0; }
        if (!v) {
            int vol;
            if (sHsdnPicAll - sHsdnKeys[ki].win >= HSDN_WIN) { sHsdnKeys[ki].win = sHsdnPicAll; sHsdnKeys[ki].nnew = 0; }
            vol = sHsdnKeys[ki].nnew >= HSDN_MAXNEW || sHsdnPicAll < sHsdnKeys[ki].until;
            if (vol && sHsdnPicAll >= sHsdnKeys[ki].until) sHsdnKeys[ki].until = sHsdnPicAll + HSDN_QUIET;
            if (vol || sHsdnNVars >= HSDN_VAR || sHsdnUsed + nb > sizeof sHsdnPool) {
                ++sHsdnC[vol ? HC_VOL : HC_FULL];
                if (!vol) sHsdnWantReset = 1;
                __PortGXFifoWriteBytes(sRecBuf, n);
                sHsdnC[HC_STREAM] += n;
                return;
            }
            {
                struct HsdnVar* nv = &sHsdnVars[sHsdnNVars];
                nv->h = h; nv->nb = nb; nv->p = sHsdnPool + sHsdnUsed;
                nv->phys = port_host_to_phys(nv->p);
                memcpy(nv->p, sRecBuf, nb);
                gxglue_notify_write(nv->p, nb);
                sHsdnUsed += nb;
                sHsdnIdx[i] = (uint16_t) (++sHsdnNVars);
                v = nv;
                ++sHsdnC[HC_NEW];
                ++sHsdnKeys[ki].nnew;
            }
        }
        sHsdnKeys[ki].key = key;
        sHsdnKeys[ki].v = v;
    }
    call[0] = 0x40;
    call[1] = (uint8_t) (v->phys >> 24); call[2] = (uint8_t) (v->phys >> 16); call[3] = (uint8_t) (v->phys >> 8); call[4] = (uint8_t) v->phys;
    call[5] = (uint8_t) (nb >> 24); call[6] = (uint8_t) (nb >> 16); call[7] = (uint8_t) (nb >> 8); call[8] = (uint8_t) nb;
    __PortGXFifoWriteBytes(call, 9);
    sHsdnC[HC_STREAM] += 9;
}
static void hsdn_picture(void) {
    if (sHsdnMode != 1) return;
    ++sHsdnPicAll;
    /* a full pool: when the front end and back end are done with everything written (nothing in flight can name a list), start it again; the front end's
     * entries for the old lists are told from the new bytes by the write notice every new variant carries */
    if (sHsdnWantReset && sHsdnPicAll - sHsdnResetAt >= 600u && !sRec) {
        gxglue_drain();
        memset(sHsdnVars, 0, sizeof sHsdnVars);
        memset(sHsdnKeys, 0, sizeof sHsdnKeys);
        memset(sHsdnIdx, 0, sizeof sHsdnIdx);
        sHsdnNVars = 0; sHsdnUsed = 0; sHsdnWantReset = 0; sHsdnResetAt = sHsdnPicAll; ++sHsdnResets;
    }
    if (++sHsdnPics >= 300) {
        char line[300];
        const uint32_t p = sHsdnPics;
        snprintf(line, sizeof line, "hsdnative: per picture over %u: %u material lists (%u by the material's last, %u by content, %u new, %u not state, %u animated, %u pool full), %u bytes captured, %u in the stream; %u variants, pool %u of %u KiB, %u restarts",
                 p, sHsdnC[HC_CAP] / p, sHsdnC[HC_KEY] / p, sHsdnC[HC_CONT] / p, sHsdnC[HC_NEW], sHsdnC[HC_INL], sHsdnC[HC_VOL], sHsdnC[HC_FULL], sHsdnC[HC_BYTES] / p, sHsdnC[HC_STREAM] / p, sHsdnNVars, sHsdnUsed >> 10, (unsigned) (sizeof sHsdnPool >> 10), sHsdnResets);
        gxglue_log_line(line);
        if (sHsdnMode == 2) {
            uint32_t i;
            for (i = 0; i < 0x10000; ++i) if (sHsdnDiff[i] > p / 4) { snprintf(line, sizeof line, "hsdnative: differs %s %X: %u per picture", i >= 0x3000 && i < 0xFFFE ? "indexed" : i >= 0x200 && i < 0x3000 ? "XF" : i >= 0x100 && i < 0x200 ? "CP" : i < 0x100 ? "BP" : "len", i & 0xFFFFu, sHsdnDiff[i] / p); gxglue_log_line(line); }
            memset(sHsdnDiff, 0, sizeof sHsdnDiff);
        }
        memset(sHsdnC, 0, sizeof sHsdnC);
        sHsdnPics = 0;
    }
}

/* ---- GPU skinning side channel (see __PortGXSkinMode in gx_port.h) ------------------------------------------------ */
/* XF register 0x1007 (an unused one: "performance 1") is the skin mode word of the next draw: 0 off, 1 / 2 / 4 = bones a slot. */
void __PortGXSkinMode(uint32_t n) {
    GX_WRITE_U8(0x10);
    GX_WRITE_U32(0x1007u);
    GX_WRITE_U32(n);
}
/* One slot's table entry: `n` (1..16) floats into normal matrix memory at word 0x400 + 3 * row, where GXLoadNrmMtxImm(m, row) puts its 3x3. */
void __PortGXSkinSlot(uint32_t row, const float* words, uint32_t n) {
    const uint32_t addr = 0x400u + row * 3u;
    uint32_t i;
    if (sShMode > 0) {
        if (addr + n <= 0x600u) {
            for (i = 0; i < n; i++) sXmTag[addr + i] = 0;
        } else {
            __PortGXShXmForget();
        }
    }
    if (n > 0 && n <= 16) {
        __PortGXFifo_xf_words((uint16_t) addr, words, (uint16_t) n);
        return;
    }
    GX_WRITE_U8(0x10);
    GX_WRITE_U32(addr | ((n - 1u) << 16));
    for (i = 0; i < n; i++) GX_WRITE_F32(words[i]);
}
/* One 3x4 bone matrix (12 floats) into virtual XF bone table 0x0800..0x0AFF (bone 0..63). */
void __PortGXSkinBone(uint32_t bone, const float* mtx12) {
    __PortGXFifo_xf_f32((0x0800u + bone * 12u) | (11u << 16), mtx12, 12u, 0);
}

/* ---- hsdnative Phase 2 Core-0 ring & scratch helpers (hsd_native.h) ---- */
static uint32_t sFreeBufHandles[4096];
static uint32_t sFreeBufCount;
static uint32_t sFreeMobjHandles[4096];
static uint32_t sFreeMobjCount;

int __PortGXHsdnMode(void) {
    if (sHsdnMode < 0) hsdn_init();
    return sHsdnMode;
}

int __PortGXHsdnReady(void) {
    if (sHsdnMode < 0) hsdn_init();
    return sHsdnMode == 2 && sHsdnOk && sLinked && sStaging && !sRedirected && !sRec && !sScratch && !sInFlush;
}

static struct __GXData_struct sScratchSavedGx;

int __PortGXHsdnScratchBegin(uint8_t* buf, uint32_t cap) {
    if (sHsdnMode < 0) hsdn_init();
    if (sHsdnMode != 2 || !sHsdnOk || !sLinked || !sStaging || sRedirected || sRec || sScratch || sInFlush) return 0;
    if (gx->dirtyState) __GXSetDirtyState();
    memcpy(&sScratchSavedGx, gx, sizeof(sScratchSavedGx));
    sScratchSavePtr = __PortGXFifoPtr;
    sScratchSaveLimit = __PortGXFifoLimit;
    sScratchBuf = buf;
    sScratch = 1;
    sScratchOver = 0;
    sh_live();
    __PortGXFifoPtr = buf;
    __PortGXFifoLimit = buf + cap;
    return 1;
}

uint32_t __PortGXHsdnScratchEnd(void) {
    uint32_t len = 0;
    if (!sScratch) return 0;
    if (gx->dirtyState) __GXSetDirtyState();
    if (!sScratchOver && __PortGXFifoPtr >= sScratchBuf) {
        len = (uint32_t) (__PortGXFifoPtr - sScratchBuf);
    }
    __PortGXFifoPtr = sScratchSavePtr;
    __PortGXFifoLimit = sScratchSaveLimit;
    {
        uint32_t cpEn = gx->cpEnable;
        memcpy(gx, &sScratchSavedGx, sizeof(*gx));
        gx->cpEnable = cpEn;
    }
    sScratch = 0;
    sScratchBuf = NULL;
    sh_live();
    return sScratchOver ? 0u : len;
}

void __PortGXHsdnFlushDirty(void) {
    if (!sScratch && !sRec && !sRedirected && sLinked && sStaging && gx->dirtyState) {
        __GXSetDirtyState();
    }
}

void* __PortGXHsdnAlloc(uint32_t bytes, uint32_t* out_token) {
    uint32_t aligned, off;
    int seg;
    if (!__PortGXHsdnReady() || !out_token || bytes == 0 || bytes > HSDN_NATIVE_SEG_SIZE) return NULL;
    if ((size_t) (__PortGXFifoLimit - __PortGXFifoPtr) < 5u) __PortGXFifoOverflow();
    aligned = (bytes + 3u) & ~3u;
    seg = sThreaded ? (sSeg & 1) : 0;
    if (sThreaded ? gx_ring_switch(&sNativeRing, sNativePos[seg], aligned) : sNativePos[seg] + aligned > HSDN_NATIVE_SEG_SIZE) {
        if (sThreaded) {
            ++sNativeSwitches;
            pipe_publish();
            pipe_switch();
            set_limit_t();
            seg = sSeg & 1;
        } else {
            __PortGXFifoFlush();
            if (sNativePos[0] + aligned > HSDN_NATIVE_SEG_SIZE) return NULL;
        }
    }
    off = sNativePos[seg];
    sNativePos[seg] = off + aligned;
    sNativePicBytes += aligned;
    if (sNativePldw) {
        const uint8_t* next = sNativeSeg[seg] + off + aligned;
        uint32_t k;
        for (k = 1; k <= sNativePldw; ++k) gx_ring_fetch(next + k * 32u);
    }
    if (sThreaded) sHsdnPubBytes += aligned;
    *out_token = ((uint32_t) seg << 31) | off;
    return sNativeSeg[seg] + off;
}

void __PortGXHsdnEmit(uint32_t token) {
    uint8_t* p;
    if ((size_t) (__PortGXFifoLimit - __PortGXFifoPtr) < 5u) __PortGXFifoOverflow();
    p = __PortGXFifoPtr;
    p[0] = HSDN_OP_NATIVE;
    p[1] = (uint8_t) (token & 0xFFu);
    p[2] = (uint8_t) ((token >> 8) & 0xFFu);
    p[3] = (uint8_t) ((token >> 16) & 0xFFu);
    p[4] = (uint8_t) ((token >> 24) & 0xFFu);
    __PortGXFifoPtr = p + 5;
    if (sThreaded) ++sHsdnPubPkts;
    else sHsdnLastEmitPos = (uint32_t) (__PortGXFifoPtr - sStaging);
    if (__PortGXFifoPtr >= __PortGXFifoLimit) {
        __PortGXFifoOverflow();
    } else if ((sHsdnPubPkts >= 48u || sHsdnPubBytes >= (12u << 10)) &&
               sThreaded && sLinked && !sRedirected && !sRec && !sScratch && !sInFlush &&
               __PortGXFifoPtr > sStaging + sPub) {
        pipe_publish();
        set_limit_t();
    }
}

/* Packets another thread fills (draw_prep.c): one __PortGXHsdnAlloc for all of them; each is put into the stream later, when it is complete. */
uint32_t __PortGXHsdnEpoch(void) { return sThreaded ? sNativeEpoch : 0u; }
void __PortGXHsdnSetSegHook(void (*fn)(int seg)) { sNativeSegHook = fn; }
/* Emits such a packet where it lies.  0: nothing written, because the stream has gone on to another segment since the allocation (the packet's
 * segment could then be recycled before the front end gets to this token).  had / want: the header it was filled with / it must have. */
int __PortGXHsdnEmitOwn(uint32_t token, uint32_t bytes, uint32_t epoch, void* pkt, const uint32_t had[4], const uint32_t want[4]) {
    if (!sThreaded || !__PortGXHsdnReady()) return 0;
    if ((size_t) (__PortGXFifoLimit - __PortGXFifoPtr) < 5u) __PortGXFifoOverflow();   /* (before the check: this may change the segment; the emit below then cannot) */
    if (epoch != sNativeEpoch) return 0;
    if (((had[0] ^ want[0]) | (had[1] ^ want[1]) | (had[2] ^ want[2]) | (had[3] ^ want[3])) != 0u) memcpy(pkt, want, 16);
    sHsdnPubBytes += (bytes + 3u) & ~3u;   /* (the front end is handed work at the same pace as for a packet written here) */
    __PortGXHsdnEmit(token);
    return 1;
}

void __PortGXHsdnLeaveRaw(void) {
    uint32_t tok = 0;
    HsdNativeSyncRawPkt* p = (HsdNativeSyncRawPkt*) __PortGXHsdnAlloc(sizeof(HsdNativeSyncRawPkt), &tok);
    if (p) {
        p->hdr.tag = HSDN_SYNC_RAW;
        p->hdr.flags = 0;
        p->hdr.bytes = (uint16_t) sizeof(HsdNativeSyncRawPkt);
        __PortGXHsdnEmit(tok);
    }
}

/* GXV_FE_ORDER=1 (the default): the lowest free number instead of the one freed last.  The front end's tables are indexed by these numbers; after a match they come
 * back in the order the scene was torn down in, and the next match's draws then jump through the tables. */
static uint32_t take_handle(uint32_t* list, uint32_t* count) {
    static unsigned gen;
    static int low;
    uint32_t i, at = *count - 1u, h;
    if (melee_ab_changed(&gen)) { const char* e = getenv("GXV_FE_ORDER"); low = !(e && *e) || atoi(e) != 0; }
    if (low) for (i = 0; i < *count; ++i) if (list[i] < list[at]) at = i;
    h = list[at];
    list[at] = list[--*count];
    return h;
}
uint32_t __PortGXHsdnAllocBufHandle(void) {
    if (sFreeBufCount > 0) return take_handle(sFreeBufHandles, &sFreeBufCount);
    return sNextBufHandle++;
}

void __PortGXHsdnFreeBufHandle(uint32_t handle) {
    if (!handle) return;
    if (sFreeBufCount < 4096u) sFreeBufHandles[sFreeBufCount++] = handle;
}

uint32_t __PortGXHsdnAllocMobjHandle(void) {
    if (sFreeMobjCount > 0) return take_handle(sFreeMobjHandles, &sFreeMobjCount);
    return sNextMobjHandle++;
}

void __PortGXHsdnFreeMobjHandle(uint32_t handle) {
    if (!handle) return;
    if (sFreeMobjCount < 4096u) sFreeMobjHandles[sFreeMobjCount++] = handle;
}
