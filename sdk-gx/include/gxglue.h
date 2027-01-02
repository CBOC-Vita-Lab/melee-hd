/* gxglue.h - the platform-facing API of the Dolphin-GX-SDK -> vgx glue (libgxglue). See sdk-gx/README.md. */
#ifndef GXGLUE_H
#define GXGLUE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct gxglue_config {
    int render_width, render_height;   /* back end render size; 0,0 = follow the EFB (640x456 by default) */
    int efb_width, efb_height;         /* 0 = 640 x 456 (every Melee render mode is 640 x 480 with a 456+ EFB; set what GXInit's mode says) */
    int auto_regions;                  /* map a host pointer in no registered region on first use (see README "address mapping") */
    int hash_always;                   /* nonzero: no write tracking; textures / lists are content-hashed on every use (exact, slower; the safe fallback while the platform hooks are incomplete) */
    int headless;                      /* nonzero: no window, GL on a surfaceless EGL context (the only mode so far) */
} gxglue_config;

/* Memory. The GPU registers hold 26-bit "physical" addresses; every host buffer the GX API can be given (textures, TLUTs,
 * vertex arrays, display lists, EFB copy targets, XFBs) must lie in a registered region. Returns the region's logical
 * physical base, or 0xFFFFFFFF if the 64 MiB logical space is exhausted. Registering a region also makes vgx cache
 * decodes of it (at most 16 regions are tracked by the caches; more still map, but their content is hashed). */
uint32_t gxglue_add_region(void* host, uint32_t size);

/* Bring-up / tear-down. gxglue_init creates the EGL/GLES2 context on the calling thread, which must be the only thread that
 * calls GX (the front end and back end run inline on it). Call before GXInit. Returns 0 on success. */
int gxglue_init(const gxglue_config* cfg);
void gxglue_shutdown(void);

/* Vertex array byte order. Retail GXSetArray has no endianness; the data's owner knows (disc model data is big-endian, arrays
 * built by game code at run time are host order). Call right after GXSetArray: cp_array_index = attr - GX_VA_POS (POS 0 ... TEX7 11).
 * Default big-endian (the console's memory image); gxglue_set_all_arrays_le(1) for data cooked to little-endian at install.
 * Big-endian arrays take the front end's general decode path; the unrolled fast paths need little-endian arrays (est. 1.5-3x). */
void gxglue_set_array_le(int cp_array_index, int little_endian);
void gxglue_set_all_arrays_le(int little_endian);
#define GXGLUE_ARRAY_INDEX(attr) ((int) (attr) - 9 /* GX_VA_POS */)

/* Cache coherence: vgx keeps decoded textures / display lists / vertex arrays keyed by write generations of the guest memory.
 * Anything that changes memory the GPU may read without the data-cache calls the SDK sees must say so:
 *   DCFlushRange / DCStoreRange / DCInvalidateRange  -> gxglue_notify_write  (the platform's versions call it)
 *   DVD / archive read completion, file cache fill   -> gxglue_notify_write over the destination
 *   heap free / realloc of a texture, list or array  -> gxglue_notify_write over the block (before reuse)
 *   HSD archive relocation / parse (in-place byte swap) -> gxglue_notify_write over the archive
 *   GXInvalidateTexAll / GXInvalidateVtxCache         -> nothing (they only write BP/CP commands vgx ignores: they do NOT invalidate anything)
 * gxglue_invalidate_all bumps every registered region (use on scene/archive-set changes when unsure; cost ~ region size / 4 KiB). */
void gxglue_notify_write(const void* p, size_t n);
void gxglue_invalidate_all(void);

/* Interrupt delivery. The SDK installs handlers for the PE token (irq 0x12) and PE finish (irq 0x13) interrupts with
 * __OSSetInterruptHandler. The platform's OS layer forwards that call to gxglue_irq_register (or the glue's own os_shim does);
 * the glue calls the handler synchronously from inside GXFlush when the front end reaches the command. */
typedef void (*gxglue_irq_handler)(int16_t irq, void* context);
void gxglue_irq_register(int irq, gxglue_irq_handler h);

/* Frames. A display copy (GXCopyDisp) ends a frame: the front end hands it to the back end, which draws it inline. */
void gxglue_request_png(const char* path);           /* write the next display copy as a PNG (RGBA8, alpha forced opaque) */
uint64_t gxglue_frames(void);
int gxglue_last_frame(const uint8_t** rgba_top_first, int* w, int* h);

/* The threaded pipeline (MELEE_VGX_THREADS, see gx_glue.cpp): 0 inline (default off the console), 1 the front end on its own thread and the back end on a third,
 * 2 the same with the order of events of the inline mode (every GXFlush waits for the front end and runs the interrupts it raised). gxglue_init starts the
 * threads; the OS layer calls gxglue_deliver at its interrupt points and gxglue_irq_wait where the retail SDK would sleep on the finish interrupt. */
int gxglue_threaded(void);
void gxglue_deliver(void);                           /* game thread: run the handlers of the PE finish / token interrupts the front end has raised (non-blocking) */
void gxglue_irq_wait(void);                          /* game thread: block until at least one such interrupt came, and run the handlers */
void gxglue_pace(void);                              /* host harness: at each frame boundary, wait until the front end is at most one frame behind the game */
void gxglue_wait_fe_idle(void);                      /* game thread: flush FIFO and wait until Core 2 front end finishes parsing everything published (safe in Mode 1 too) */
void gxglue_drain(void);                             /* wait for the front end and the back end to finish everything written (publishes the unflushed tail first) */
void gxglue_set_game_thread_check(int (*fn)(void));  /* the platform's "is this the game thread" (default: the thread that called gxglue_init, by pthread_self) */
void gxglue_set_copy_hook(void (*fn)(void));         /* fn runs on the game thread inside GXCopyDisp, before the copy is written: it calls gxglue_tag_picture */
void gxglue_tag_picture(uint32_t flags, void* ptr);  /* game thread: facts about the picture this copy finishes; they travel in the stream with the copy */
void gxglue_picture_tag(uint32_t* flags, void** ptr);/* the present hook (any thread it runs on): the tag of the picture being presented (0, NULL if none) */
int gxglue_tag_selftest(int on);                   /* tests: on=1 checks that picture N arrives with the Nth tag (the copy hook must tag a counter); returns the mismatches so far */
void gxglue_notify_free(const void* p, size_t n);    /* game thread: a heap block was freed (in stream order; a big block waits for the front end) */
/* GXV_PREWARM: a texture the game will draw with later is decoded and sent now (in stream order, on the front end's thread; the picture that is handed over next carries
 * the upload).  The fields are GXInitTexObj / GXInitTexObjLOD / GXInitTlutObj's; tlut only for the colour-indexed formats.  The memory must stay as it is, as for a draw. */
typedef struct gxglue_texture {
    const void* image;
    const void* tlut;
    float max_lod;
    uint16_t width, height, tlut_entries;
    uint8_t format, wrap_s, wrap_t, min_filt, mag_filt, mipmap, tlut_fmt;
} gxglue_texture;
void gxglue_prewarm_texture(const gxglue_texture* t);
int gxglue_drain_ms(unsigned ms);                    /* gxglue_drain for at most ms milliseconds; 1 when everything is finished */
void gxglue_busy(unsigned* chunks, int* fe, unsigned* jobs, int* be);  /* what gxglue_drain_ms still waits for */
void gxglue_pipe_reset(void);                        /* gx_fifo_gc.c: the unpublished tail was thrown away (GXAbortFrame) */
void gxglue_set_thread_init(void (*fn)(int role));   /* role 0 front end, 1 back end: called on the new thread first (core, priority) */
uint64_t gxglue_game_wait_ns(void);                  /* game thread's time waiting for the pipeline (segments, interrupts) */

/* Statistics for the micro-benchmark / budgeting: nanoseconds spent in the front end (stream parse) since the last reset. */
uint64_t gxglue_frontend_ns(void);
uint64_t gxglue_stream_bytes(void);
uint64_t gxglue_backend_ns(void);   /* time in vgx::backend::Execute (GL on llvmpipe here: NOT representative of the Vita GPU) */
void gxglue_reset_stats(void);

#ifdef __cplusplus
}
#endif
#endif
