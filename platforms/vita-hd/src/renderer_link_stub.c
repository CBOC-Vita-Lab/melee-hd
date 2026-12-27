/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Weak defaults of vita_renderer_link.h: the platform layer links and runs headless.  A renderer's strong definitions replace these. */
#include "vita_renderer_link.h"

#include <stdlib.h>

__attribute__((weak)) int melee_hd_renderer_init(void) { return 0; }
__attribute__((weak)) void melee_hd_renderer_shutdown(void) {}
__attribute__((weak)) void melee_hd_renderer_register_memory(void* base, uint32_t size) { (void) base; (void) size; }
__attribute__((weak)) void melee_hd_renderer_notify_write(const void* p, size_t n) { (void) p; (void) n; }
__attribute__((weak)) void melee_hd_renderer_notify_free(const void* p, size_t n) { melee_hd_renderer_notify_write(p, n); }
__attribute__((weak)) void melee_hd_renderer_textures_dirty(void) {}
__attribute__((weak)) void melee_hd_renderer_deliver_irqs(void) {}

__attribute__((weak)) MeleeVideoImage* melee_hd_video_image_create(uint32_t width, uint32_t height)
{
    MeleeVideoImage* image = calloc(1, sizeof(*image));
    if (!image) return NULL;
    image->stride = width * 4u;
    image->pixels = calloc(height, image->stride);
    if (!image->pixels) { free(image); return NULL; }
    image->width = width;
    image->height = height;
    return image;
}

__attribute__((weak)) void melee_hd_video_image_destroy(MeleeVideoImage* image)
{
    if (!image) return;
    free(image->pixels);
    free(image);
}

__attribute__((weak)) void melee_hd_video_overlay_show(const MeleeVideoImage* image, int force_full_width)
{
    (void) image;
    (void) force_full_width;
}

__attribute__((weak)) void melee_hd_video_wait_idle(void) {}
