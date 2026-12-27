/* SPDX-License-Identifier: GPL-3.0-or-later */
/* THE LINK POINT between the platform layer and the renderer (the vgx host of the gx-glue agent).  The platform layer never includes a
 * renderer header; everything it needs from the renderer is below, and the weak defaults in renderer_link_stub.c make the platform link and
 * run without one (movies fall back to a CPU buffer that is never shown, GX does nothing).
 *
 * To connect: the vgx host (vgx/vgx/vita/ , Galaxy vgx_host_galaxy_vita.cpp pattern) defines strong versions of these functions. */
#ifndef MELEE_HD_VITA_RENDERER_LINK_H
#define MELEE_HD_VITA_RENDERER_LINK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Process start (after options/cores are read) and end.  vitaGL init, vgx start, front/back end threads (they ask melee_cores_mask /
 * melee_cores_priority for MELEE_ROLE_VGX_FRONT / VGX_BACK / VGX_FINISH).  Return < 0 to abort the boot. */
int melee_hd_renderer_init(void);
void melee_hd_renderer_shutdown(void);

/* The memory the GX stream may point at (textures, TLUTs, vertex arrays, display lists, EFB copy targets): MEM1 at OSInit.  The renderer maps host
 * pointers to the 26-bit "physical" addresses of the GPU registers through these regions (sdk-gx: gxglue_add_region). */
void melee_hd_renderer_register_memory(void* base, uint32_t size);
/* CPU wrote memory the GPU may read without the data-cache calls the SDK sees (DVD completion, DCFlushRange / DCStoreRange, archive relocation):
 * vgx's decoded-texture / display-list caches are keyed by write generation.  No-op while the renderer runs hash_always. */
void melee_hd_renderer_notify_write(const void* p, size_t n);
/* A heap block was freed (game thread; it may have held GX data).  The threaded renderer applies this in the GX stream's order, so a picture it is
 * still parsing cannot re-validate a cache entry after the free; a big block makes the game wait until everything written so far has been parsed. */
void melee_hd_renderer_notify_free(const void* p, size_t n);

/* Threaded renderer (MELEE_VGX_THREADS): the GX interrupts (PE finish, draw-sync token) the front end's thread raised run their handlers on the game
 * thread when this is called.  The platform calls it at its interrupt points (os.c melee_vita_os_run_alarms: interrupts enabled, not inside another handler).
 * Non-blocking; nothing to do when the renderer is inline. */
void melee_hd_renderer_deliver_irqs(void);

/* THP / decoded textures changed in guest memory behind the renderer's back (thp.c writes the I8 tile planes the game then uploads as
 * textures): bump the texture-cache write epoch (vgx: the same event as GXInvalidateTexAll for a range). */
void melee_hd_renderer_textures_dirty(void);

/* Full-frame CPU image for the opening movie (MTH, hardware JPEG decode writes RGBA8888 into `pixels`): create N of them, show one as an overlay
 * instead of the 3D frame.  `pixels` must stay valid and CPU-writable until destroy; stride in bytes.  show(NULL) = black overlay.
 * force_full_width: stretch to the whole panel, otherwise keep the movie's aspect (pillarbox). */
typedef struct MeleeVideoImage {
    void* pixels;
    uint32_t width, height, stride;
    void* renderer_handle;   /* the renderer's own texture object, opaque to the platform */
} MeleeVideoImage;

MeleeVideoImage* melee_hd_video_image_create(uint32_t width, uint32_t height);
void melee_hd_video_image_destroy(MeleeVideoImage* image);
void melee_hd_video_overlay_show(const MeleeVideoImage* image_or_null, int force_full_width);
/* Wait until the GPU no longer reads any image handed to overlay_show (before the decoder reuses its pixels). */
void melee_hd_video_wait_idle(void);

#ifdef __cplusplus
}
#endif
#endif
