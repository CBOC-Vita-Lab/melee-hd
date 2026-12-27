/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * THP video frames on Vita.
 *
 * The portable decoder (aurora's THPVideoDecode) needs ~130 ms per frame here,
 * four times the movie's budget, so frames go through the Vita's JPEG codec
 * instead: the THP scan is restored to a standard JPEG byte stream, the codec
 * decodes it into planar YCbCr, and the planes are written into the GX I8 tile
 * layout the game uploads as textures.  The portable decoder stays as the
 * fallback until the codec has proved itself on a frame.
 *
 * Even through the codec a frame costs far more than the 16 ms the main thread
 * has, so the work runs on its own thread, one frame behind the game: each call
 * collects the frame the worker finished, hands it the new one, and returns.
 * The main thread is then left with two memcpys instead of a whole decode, and
 * the movie's own catch-up logic (lbmthp) keeps audio and video together by
 * dropping frames that arrive late.
 */
#include "vita_renderer_link.h"
#include "vita_cores.h"
#include "jpeg_hw.h"
#include "vita_log.h"

#include <dolphin/thp.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#define THP_MAX_JPEG (512u * 1024u)
#define THP_DECODE_STACK (128u * 1024u)
#define THP_DONE_TIMEOUT_US 2000000u
#define THP_MAX_HW_PROBE_FAILS 5u

extern uint32_t melee_vita_resume_epoch(void) __attribute__((weak));
extern uint32_t melee_vita_app_resume_epoch(void) __attribute__((weak));

static uint32_t thp_resume_epoch(void)
{
    if (melee_vita_app_resume_epoch != NULL) return melee_vita_app_resume_epoch();
    return melee_vita_resume_epoch != NULL ? melee_vita_resume_epoch() : 0u;
}

static struct melee_vita_opening_jpeg_hw* s_hw;
static unsigned char* s_standard;
static size_t s_standard_size;
static unsigned int s_width, s_height;
static unsigned int s_movie_width, s_movie_height;
static size_t s_dst_y_size, s_dst_uv_size;
static int s_hw_ready = -1; /* -1 untried, 0 unavailable, 1 ready */
static unsigned int s_consec_failures;
static unsigned int s_hw_probe_failures;
static uint32_t s_thp_resume_epoch;
static int s_worker_stalled;

/* Timing and frame accounting, over a 60 frame window. */
static SceUInt64 s_main_us, s_worker_us, s_stage_us, s_bridge_us, s_decode_us,
    s_tile_us, s_copy_us;
static unsigned int s_codec_frames, s_fallback_frames, s_lost_frames;

/* Worker state. */
static SceUID s_thread = -1;
static SceUID s_work_sema = -1;
static SceUID s_done_sema = -1;
static int s_pipeline = -1; /* -1 untried, 0 unavailable, 1 running */
static int s_pending;       /* the worker holds a frame */
static unsigned char* s_staged;
static size_t s_staged_size;
static unsigned char* s_hold_y;
static unsigned char* s_hold_u;
static unsigned char* s_hold_v;
static size_t s_hold_y_size, s_hold_uv_size;
static int s_worker_result;

static size_t tiled_plane_bytes(unsigned int width, unsigned int height)
{
    const size_t tiles_x = ((size_t) width + 7u) / 8u;
    const size_t tiles_y = ((size_t) height + 3u) / 4u;
    return tiles_x * tiles_y * 32u;
}

static int valid_codec_dims(unsigned int width, unsigned int height)
{
    return width >= 16u && height >= 8u &&
           width <= 1024u && height <= 1024u &&
           (width % 16u) == 0u && (height % 8u) == 0u;
}

static int parse_jpeg_dimensions(const unsigned char* data, size_t size,
                                 unsigned int* width_out,
                                 unsigned int* height_out)
{
    size_t pos = 2u;
    if (data == NULL || size < 4u || data[0] != 0xffu || data[1] != 0xd8u)
        return 0;
    while (pos + 1u < size) {
        unsigned char marker;
        size_t seg_len;
        if (data[pos] != 0xffu) return 0;
        while (pos < size && data[pos] == 0xffu) ++pos;
        if (pos >= size) return 0;
        marker = data[pos++];
        if (marker == 0xd8u || marker == 0x01u ||
            (marker >= 0xd0u && marker <= 0xd7u))
            continue;
        if (marker == 0xd9u || marker == 0xdau) return 0;
        if (pos + 2u > size) return 0;
        seg_len = ((size_t) data[pos] << 8u) | data[pos + 1u];
        if (seg_len < 2u || seg_len > size - pos) return 0;
        if (marker >= 0xc0u && marker <= 0xc3u) {
            if (seg_len < 7u) return 0;
            *height_out = ((unsigned int) data[pos + 3u] << 8u) | data[pos + 4u];
            *width_out = ((unsigned int) data[pos + 5u] << 8u) | data[pos + 6u];
            return 1;
        }
        pos += seg_len;
    }
    return 0;
}

static void destroy_codec(void)
{
    if (s_hw != NULL) {
        melee_vita_opening_jpeg_hw_destroy(s_hw);
        s_hw = NULL;
    }
    s_width = 0u;
    s_height = 0u;
    s_hw_ready = -1;
    s_consec_failures = 0u;
    s_hw_probe_failures = 0u;
}

static int try_recover_stalled_worker(void)
{
    if (!s_worker_stalled) return 1;
    if (s_done_sema < 0) return 0;
    /* Non-blocking poll: if the worker finished its slow/post-sleep decode, reclaim
     * its completion token and reset HW JPEG so subsequent frames/stills recover cleanly. */
    if (sceKernelPollSema(s_done_sema, 1) >= 0) {
        s_pending = 0;
        s_worker_stalled = 0;
        if (s_thread >= 0) s_pipeline = 1;
        destroy_codec();
        melee_vita_log_info("[THP] stalled decode worker recovered; HW codec reset");
        return 1;
    }
    return 0;
}

static int drain_worker(void)
{
    if (s_worker_stalled && !try_recover_stalled_worker()) return 0;
    if (s_pending) {
        SceUInt timeout = THP_DONE_TIMEOUT_US;
        const int rc = sceKernelWaitSema(s_done_sema, 1, &timeout);
        if (rc < 0) {
            s_worker_stalled = 1;
            melee_vita_log_warn("[THP] decode worker timed out (0x%08x); using software fallback until worker recovers",
                                (unsigned) rc);
            return 0;
        }
        s_pending = 0;
    }
    return 1;
}

static void check_resume_reset(void)
{
    const uint32_t ep = thp_resume_epoch();
    if (ep != s_thp_resume_epoch) {
        s_thp_resume_epoch = ep;
        s_hw_probe_failures = 0u;
        if (drain_worker()) {
            destroy_codec();
            melee_vita_log_info("[THP] re-initializing HW JPEG codec after resume (epoch=%u)", (unsigned) ep);
        }
    }
}

/* THP stores an ordinary baseline JPEG whose entropy-coded scan has already
 * been unescaped, which an ordinary decoder reads as a marker: it stops early
 * and returns a mostly
 * neutral frame.  Restore JPEG byte stuffing (0xff -> 0xff 0x00) between the
 * SOS header and the final EOI marker before handing the frame to a decoder.
 *
 * MvOpen.mth does not use JPEG restart intervals.  Reject one if it appears
 * rather than accidentally converting a restart marker into entropy data. */
static int make_standard_jpeg(const unsigned char* source,
                              size_t source_size,
                              unsigned char* destination,
                              size_t destination_capacity,
                              size_t* destination_size)
{
    if (source == NULL || destination == NULL || destination_size == NULL ||
        source_size < 4u || source[0] != 0xffu || source[1] != 0xd8u)
        return 0;

    size_t position = 2u;
    size_t scan_start = 0u;
    int has_restart_interval = 0;
    while (position + 1u < source_size) {
        if (source[position] != 0xffu) return 0;
        while (position < source_size && source[position] == 0xffu)
            ++position;
        if (position >= source_size) return 0;
        const unsigned char marker = source[position++];
        if (marker == 0xd8u) continue;
        if (marker == 0xd9u) return 0;
        if (marker >= 0xd0u && marker <= 0xd7u) continue;
        if (marker == 0x01u) continue;
        if (position + 2u > source_size) return 0;
        const size_t segment_size =
            ((size_t) source[position] << 8u) | source[position + 1u];
        if (segment_size < 2u || segment_size > source_size - position)
            return 0;
        if (marker == 0xddu) has_restart_interval = 1;
        position += segment_size;
        if (marker == 0xdau) {
            scan_start = position;
            break;
        }
    }
    if (scan_start == 0u || has_restart_interval) return 0;

    /* The scan has to stop at the picture's end-of-image marker: the codec
     * rejects a stream that carries anything past the last MCU, so the window
     * cannot simply be stuffed wholesale. */
    size_t eoi = source_size;
    for (size_t i = source_size - 1u; i > scan_start; --i) {
        if (source[i - 1u] == 0xffu && source[i] == 0xd9u) {
            eoi = i - 1u;
            break;
        }
    }
    if (eoi == source_size) return 0;

    if (scan_start > destination_capacity) return 0;
    memcpy(destination, source, scan_start);
    size_t output = scan_start;
    for (size_t i = scan_start; i < eoi; ++i) {
        if (output + 2u > destination_capacity) return 0;
        destination[output++] = source[i];
        if (source[i] == 0xffu) destination[output++] = 0x00u;
    }
    if (destination_capacity - output < 2u) return 0;
    destination[output++] = 0xffu;
    destination[output++] = 0xd9u;
    *destination_size = output;
    return 1;
}

/* GX I8 textures are stored as 8x4 tiles in raster tile order. */
static void tile_plane(const unsigned char* source, unsigned int pitch,
                       unsigned int width, unsigned int height,
                       unsigned char* destination, size_t destination_capacity)
{
    const unsigned int tiles_x = (width + 7u) / 8u;
    const unsigned int tiles_y = (height + 3u) / 4u;
    unsigned int ty, tx, row;
    if (source == NULL || destination == NULL ||
        pitch == 0u || width > pitch)
        return;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    if ((width & 7u) == 0u && (height & 3u) == 0u &&
        (size_t) tiles_x * (size_t) tiles_y * 32u <= destination_capacity) {
        for (ty = 0; ty < tiles_y; ++ty) {
            const unsigned char* s0 = source + (size_t) (ty * 4u) * pitch;
            unsigned char* d = destination + (size_t) ty * tiles_x * 32u;
            for (tx = 0; tx + 1u < tiles_x; tx += 2u, s0 += 16, d += 64) {
                uint8x16_t r0 = vld1q_u8(s0);
                uint8x16_t r1 = vld1q_u8(s0 + pitch);
                uint8x16_t r2 = vld1q_u8(s0 + (size_t) pitch * 2u);
                uint8x16_t r3 = vld1q_u8(s0 + (size_t) pitch * 3u);
                vst1_u8(d +  0, vget_low_u8(r0)); vst1_u8(d + 32, vget_high_u8(r0));
                vst1_u8(d +  8, vget_low_u8(r1)); vst1_u8(d + 40, vget_high_u8(r1));
                vst1_u8(d + 16, vget_low_u8(r2)); vst1_u8(d + 48, vget_high_u8(r2));
                vst1_u8(d + 24, vget_low_u8(r3)); vst1_u8(d + 56, vget_high_u8(r3));
            }
            if (tx < tiles_x) {
                for (row = 0; row < 4u; ++row)
                    memcpy(d + row * 8u, s0 + (size_t) row * pitch, 8u);
            }
        }
        return;
    }
#endif
    {
        /* The codec writes its output to CDRAM, where the 8-byte reads a tile needs
         * are painfully slow.  Each band of four lines is pulled across in whole
         * rows first, then tiled out of that cached copy. */
        unsigned char band[4u * 1024u];
        if (pitch > sizeof(band) / 4u) return;
        for (ty = 0; ty < tiles_y; ++ty) {
            const unsigned int rows = (ty * 4u + 4u <= height) ? 4u : height - ty * 4u;
            for (row = 0; row < rows; ++row)
                memcpy(band + row * pitch, source + (size_t) (ty * 4u + row) * pitch, pitch);
            for (tx = 0; tx < tiles_x; ++tx) {
                const size_t out_off = (size_t) (ty * tiles_x + tx) * 32u;
                unsigned char* out;
                if (out_off + 32u > destination_capacity) continue;
                if (tx * 8u + 8u > pitch) continue;
                out = destination + out_off;
                for (row = 0; row < 4u; ++row) {
                    if (row < rows) memcpy(out + row * 8u, band + row * pitch + tx * 8u, 8u);
                    else memset(out + row * 8u, 0, 8u);
                }
            }
        }
    }
}

static int decode_with_codec(const void* jpeg, size_t jpeg_size,
                             void* tile_y, size_t tile_y_cap,
                             void* tile_u, size_t tile_u_cap,
                             void* tile_v, size_t tile_v_cap)
{
    const unsigned char* planes = NULL;
    unsigned int pitch_width = 0u, pitch_height = 0u;
    unsigned int jpeg_w = 0u, jpeg_h = 0u;
    size_t standard_size = 0u;
    if (s_hw_ready == 0) return 0;
    if (s_standard == NULL) {
        s_standard = malloc(THP_MAX_JPEG);
        s_standard_size = s_standard != NULL ? THP_MAX_JPEG : 0u;
        if (s_standard == NULL) return 0;
    }
    {
        const SceUInt64 t0 = sceKernelGetProcessTimeWide();
        const int bridged = make_standard_jpeg(jpeg, jpeg_size, s_standard,
                                               s_standard_size, &standard_size);
        s_bridge_us += sceKernelGetProcessTimeWide() - t0;
        if (!bridged) {
            /* One frame the bridge will not take is a lost frame, not a reason
             * to fall back to a decoder that costs 130 ms a frame. */
            static unsigned int bridge_failures;
            if (bridge_failures++ < 4u)
                melee_vita_log_warn("[THP] bridge failed: %u bytes",
                                    (unsigned) jpeg_size);
            return 0;
        }
    }
    if (parse_jpeg_dimensions(s_standard, standard_size, &jpeg_w, &jpeg_h)) {
        if (!valid_codec_dims(jpeg_w, jpeg_h)) {
            melee_vita_log_warn("[THP] rejected unsupported frame dimensions %ux%u",
                                jpeg_w, jpeg_h);
            return 0;
        }
        if (s_movie_width != 0u && s_movie_height != 0u &&
            (jpeg_w != s_movie_width || jpeg_h != s_movie_height)) {
            melee_vita_log_warn("[THP] frame dimensions %ux%u mismatch expected %ux%u",
                                jpeg_w, jpeg_h, s_movie_width, s_movie_height);
            return 0;
        }
        if (s_hw != NULL && (jpeg_w != s_width || jpeg_h != s_height)) {
            destroy_codec();
        }
    }
    if (s_hw == NULL) {
        struct melee_vita_opening_jpeg_hw_info info;
        struct melee_vita_opening_jpeg_hw_error error;
        s_hw = melee_vita_opening_jpeg_hw_create(s_standard, standard_size, THP_MAX_JPEG,
                                                 false, &info, &error);
        if (s_hw == NULL) {
            melee_vita_log_warn("[THP] JPEG codec unavailable (stage %d, code 0x%08x, attempt %u/%u)",
                                (int) error.stage, (unsigned) error.code,
                                s_hw_probe_failures + 1u, THP_MAX_HW_PROBE_FAILS);
            if (++s_hw_probe_failures >= THP_MAX_HW_PROBE_FAILS)
                s_hw_ready = 0;
            return 0;
        }
        s_hw_probe_failures = 0u;
        if (!valid_codec_dims(info.decoded_width, info.decoded_height) ||
            (s_movie_width != 0u && s_movie_height != 0u &&
             (info.decoded_width != s_movie_width || info.decoded_height != s_movie_height))) {
            melee_vita_log_warn("[THP] codec dimensions %ux%u invalid/mismatch (expected %ux%u)",
                                info.decoded_width, info.decoded_height,
                                s_movie_width, s_movie_height);
            destroy_codec();
            s_hw_ready = 0;
            return 0;
        }
        s_width = info.decoded_width;
        s_height = info.decoded_height;
        melee_vita_log_info("[THP] JPEG codec ready: %ux%u", s_width, s_height);
    }
    {
        const SceUInt64 t0 = sceKernelGetProcessTimeWide();
        const int ok = melee_vita_jpeg_hw_decode_planes(s_hw, s_standard, standard_size, &planes,
                                                        &pitch_width, &pitch_height);
        s_decode_us += sceKernelGetProcessTimeWide() - t0;
        if (!ok) {
            static unsigned int decode_failures;
            if (decode_failures++ < 8u)
                melee_vita_log_warn("[THP] codec rejected frame: code 0x%08x, "
                                    "%u raw -> %u bridged, scan tail %02x %02x",
                                    (unsigned) melee_vita_jpeg_hw_last_error,
                                    (unsigned) jpeg_size, (unsigned) standard_size,
                                    jpeg_size >= 2u ? ((const unsigned char*) jpeg)[jpeg_size - 2u] : 0u,
                                    jpeg_size >= 1u ? ((const unsigned char*) jpeg)[jpeg_size - 1u] : 0u);
            if (++s_consec_failures >= 5u) {
                melee_vita_log_warn("[THP] %u consecutive codec failures; resetting codec",
                                    s_consec_failures);
                destroy_codec();
            }
            return 0;
        }
        s_consec_failures = 0u;
    }
    if (pitch_width < s_width || pitch_height < s_height) return 0;
    /* 4:2:0: a full-size luma plane followed by half-size Cb and Cr. */
    {
        const SceUInt64 t0 = sceKernelGetProcessTimeWide();
        const unsigned char* cb = planes + (size_t) pitch_width * pitch_height;
        const unsigned char* cr = cb + (size_t) (pitch_width / 2u) * (pitch_height / 2u);
        tile_plane(planes, pitch_width, s_width, s_height, tile_y, tile_y_cap);
        tile_plane(cb, pitch_width / 2u, s_width / 2u, s_height / 2u, tile_u, tile_u_cap);
        tile_plane(cr, pitch_width / 2u, s_width / 2u, s_height / 2u, tile_v, tile_v_cap);
        s_tile_us += sceKernelGetProcessTimeWide() - t0;
    }
    s_hw_ready = 1;
    return 1;
}

/* ---- Worker. ---- */

/* The tiled planes the worker fills, rounded up to whole GX 8x4 tiles. */
static int ensure_hold_buffers(void)
{
    size_t y_size, uv_size;
    if (!valid_codec_dims(s_width, s_height)) return 0;
    y_size = tiled_plane_bytes(s_width, s_height);
    uv_size = tiled_plane_bytes(s_width / 2u, s_height / 2u);
    if (s_hold_y != NULL && s_hold_y_size == y_size && s_hold_uv_size == uv_size) return 1;
    free(s_hold_y);
    free(s_hold_u);
    free(s_hold_v);
    s_hold_y = malloc(y_size);
    s_hold_u = malloc(uv_size);
    s_hold_v = malloc(uv_size);
    if (s_hold_y == NULL || s_hold_u == NULL || s_hold_v == NULL) {
        free(s_hold_y);
        free(s_hold_u);
        free(s_hold_v);
        s_hold_y = s_hold_u = s_hold_v = NULL;
        s_hold_y_size = s_hold_uv_size = 0u;
        return 0;
    }
    s_hold_y_size = y_size;
    s_hold_uv_size = uv_size;
    return 1;
}

static int decode_thread(SceSize argument_size, void* argument)
{
    (void) argument_size;
    (void) argument;
    melee_cores_place_self(MELEE_ROLE_MOVIE_DECODE);
    for (;;) {
        SceUInt64 begin;
        sceKernelWaitSema(s_work_sema, 1, NULL);
        begin = sceKernelGetProcessTimeWide();
        s_worker_result = decode_with_codec(s_staged, s_staged_size,
                                            s_hold_y, s_hold_y_size,
                                            s_hold_u, s_hold_uv_size,
                                            s_hold_v, s_hold_uv_size);
        s_worker_us += sceKernelGetProcessTimeWide() - begin;
        sceKernelSignalSema(s_done_sema, 1);
    }
    return 0;
}

/* Undoes a pipeline_start that failed part-way (the staging buffer, the semaphores, the thread): nothing is left half made. */
static void pipeline_cleanup_failed(const char* what, int rc)
{
    if (s_thread >= 0) { sceKernelDeleteThread(s_thread); s_thread = -1; }
    if (s_work_sema >= 0) { sceKernelDeleteSema(s_work_sema); s_work_sema = -1; }
    if (s_done_sema >= 0) { sceKernelDeleteSema(s_done_sema); s_done_sema = -1; }
    free(s_staged);
    s_staged = NULL;
    melee_vita_log_warn("[THP] decode thread unavailable (%s: 0x%08X): movies decode on the game thread", what, (unsigned) rc);
}

static int pipeline_start(void)
{
    if (s_pipeline == 1) {
        if (s_staged == NULL) {
            s_staged = malloc(THP_MAX_JPEG);
            if (s_staged == NULL) return 0;
        }
        return 1;
    }
    if (s_pipeline == 0) return 0;
    s_pipeline = 0;
    s_thread = s_work_sema = s_done_sema = -1;
    s_staged = malloc(THP_MAX_JPEG);
    if (s_staged == NULL) { pipeline_cleanup_failed("staging buffer", 0); return 0; }
    s_work_sema = sceKernelCreateSema("melee_thp_work", 0, 0, 1, NULL);
    s_done_sema = sceKernelCreateSema("melee_thp_done", 0, 0, 1, NULL);
    if (s_work_sema < 0 || s_done_sema < 0) { pipeline_cleanup_failed("semaphore", s_work_sema < 0 ? s_work_sema : s_done_sema); return 0; }
    s_thread = sceKernelCreateThread("melee_thp", decode_thread,
                                     melee_cores_priority(MELEE_ROLE_MOVIE_DECODE), THP_DECODE_STACK, 0,
                                     melee_cores_mask(MELEE_ROLE_MOVIE_DECODE), NULL);
    if (s_thread < 0) { const int rc = s_thread; pipeline_cleanup_failed("create thread", rc); return 0; }
    {
        const int rc = sceKernelStartThread(s_thread, 0, NULL);
        if (rc < 0) { pipeline_cleanup_failed("start thread", rc); return 0; }
    }
    s_pipeline = 1;
    melee_vita_log_info("[THP] decode thread started");
    return 1;
}

/* The codec needs one frame to report the movie's dimensions, so the very
 * first frame creates it here, on the main thread, before the pipeline takes
 * over.  If dimensions change (new movie or still), recreate cleanly. */
static int prime_codec(const void* jpeg, size_t jpeg_size)
{
    unsigned int jw = 0u, jh = 0u;
    if (parse_jpeg_dimensions(jpeg, jpeg_size, &jw, &jh)) {
        if (!valid_codec_dims(jw, jh)) return 0;
        if (s_movie_width != 0u && s_movie_height != 0u &&
            (jw != s_movie_width || jh != s_movie_height))
            return 0;
        if (s_hw != NULL && (jw != s_width || jh != s_height)) {
            if (!drain_worker()) return 0;
            destroy_codec();
        }
    }
    if (s_hw != NULL) return ensure_hold_buffers();
    if (s_hw_ready == 0) return 0;
    {
        size_t standard_size = 0u;
        if (s_standard == NULL) {
            s_standard = malloc(THP_MAX_JPEG);
            s_standard_size = s_standard != NULL ? THP_MAX_JPEG : 0u;
            if (s_standard == NULL) return 0;
        }
        if (!make_standard_jpeg(jpeg, jpeg_size, s_standard, s_standard_size,
                                &standard_size))
            return 0;
        {
            struct melee_vita_opening_jpeg_hw_info info;
            struct melee_vita_opening_jpeg_hw_error error;
            s_hw = melee_vita_opening_jpeg_hw_create(s_standard, standard_size,
                                                     THP_MAX_JPEG, false, &info,
                                                     &error);
            if (s_hw == NULL) {
                melee_vita_log_warn("[THP] JPEG codec unavailable (stage %d, code 0x%08x, attempt %u/%u)",
                                    (int) error.stage, (unsigned) error.code,
                                    s_hw_probe_failures + 1u, THP_MAX_HW_PROBE_FAILS);
                if (++s_hw_probe_failures >= THP_MAX_HW_PROBE_FAILS)
                    s_hw_ready = 0;
                return 0;
            }
            s_hw_probe_failures = 0u;
            if (!valid_codec_dims(info.decoded_width, info.decoded_height) ||
                (s_movie_width != 0u && s_movie_height != 0u &&
                 (info.decoded_width != s_movie_width ||
                  info.decoded_height != s_movie_height))) {
                melee_vita_log_warn("[THP] codec dimensions %ux%u invalid/mismatch (expected %ux%u)",
                                    info.decoded_width, info.decoded_height,
                                    s_movie_width, s_movie_height);
                destroy_codec();
                s_hw_ready = 0;
                return 0;
            }
            s_width = info.decoded_width;
            s_height = info.decoded_height;
            melee_vita_log_info("[THP] JPEG codec ready: %ux%u", s_width, s_height);
        }
    }
    return ensure_hold_buffers();
}

/* Where the picture ends.
 *
 * A frame does not carry its own size: the four byte header at the start of a
 * ring slot is the size of the frame loaded into the NEXT slot, and by the time
 * a frame is decoded the slot behind it has already been refilled, so the size
 * cannot be recovered from the ring either.  lbMthp does know it at the moment
 * it issues the read, and reports it here against the slot it is reading into.
 *
 * The table holds 64 entries (>= lbmthp's 32-slot ring) so every slot stays
 * recorded until decoded, and we NEVER scan past the recorded slot bounds. */
#define THP_WINDOW_MAX (512u * 1024u)
#define THP_SIZE_SLOTS 64u

static struct {
    const void* buffer;
    unsigned int size;
} s_sizes[THP_SIZE_SLOTS];
static unsigned int s_size_cursor;
static SceUInt64 s_window_bytes;
static unsigned int s_exact_frames, s_scanned_frames;

static void free_temp_buffers(void)
{
    free(s_standard);
    s_standard = NULL;
    s_standard_size = 0u;
    free(s_staged);
    s_staged = NULL;
    s_staged_size = 0u;
    free(s_hold_y);
    free(s_hold_u);
    free(s_hold_v);
    s_hold_y = s_hold_u = s_hold_v = NULL;
    s_hold_y_size = s_hold_uv_size = 0u;
}

void pc_thp_reset(unsigned int width, unsigned int height)
{
    s_thp_resume_epoch = thp_resume_epoch();
    if (drain_worker()) {
        destroy_codec();
        if (width == 0u && height == 0u) {
            /* Movie ended: reclaim ~1.5 MiB of staging, bridge, and tiled plane buffers immediately. */
            free_temp_buffers();
        }
    }
    memset(s_sizes, 0, sizeof(s_sizes));
    s_size_cursor = 0u;
    s_movie_width = width;
    s_movie_height = height;
    if (width > 0u && height > 0u && valid_codec_dims(width, height)) {
        s_dst_y_size = (size_t) width * height;
        s_dst_uv_size = ((size_t) width * height) >> 2u;
    } else {
        s_dst_y_size = 0u;
        s_dst_uv_size = 0u;
    }
}

void pc_thp_note_frame_size(const void* buffer, unsigned int packed_size)
{
    unsigned int i;
    if (buffer == NULL) return;
    for (i = 0; i < THP_SIZE_SLOTS; ++i) {
        if (s_sizes[i].buffer == buffer) {
            s_sizes[i].size = packed_size;
            return;
        }
    }
    s_sizes[s_size_cursor].buffer = buffer;
    s_sizes[s_size_cursor].size = packed_size;
    s_size_cursor = (s_size_cursor + 1u) % THP_SIZE_SLOTS;
}

static unsigned int recorded_frame_size(const void* buffer)
{
    unsigned int i;
    for (i = 0; i < THP_SIZE_SLOTS; ++i)
        if (s_sizes[i].buffer == buffer) return s_sizes[i].size;
    return 0u;
}

static size_t frame_window(const void* jpeg)
{
    const unsigned char* bytes;
    const unsigned char* header;
    size_t packed, payload, i;
    if (jpeg == NULL) return 0u;
    bytes = jpeg;
    header = bytes - 4;
    packed = recorded_frame_size(header);

    /* Never scan past the recorded slot size: drop if unrecorded or invalid.
     * MTH frames are 32-byte padded on disc, so 0..32 padding bytes (FF 00...)
     * follow the final FF D9 inside packed - 4; scan backwards within bounds. */
    if (packed <= 8u || packed > THP_WINDOW_MAX) {
        static unsigned int missing_reports;
        if (missing_reports++ < 6u)
            melee_vita_log_warn("[THP] missing/invalid recorded frame size: packed=%u",
                                (unsigned) packed);
        return 0u;
    }
    payload = packed - 4u;
    if (payload > THP_MAX_JPEG) return 0u;
    for (i = payload; i >= 2u; --i) {
        if (bytes[i - 2u] == 0xffu && bytes[i - 1u] == 0xd9u) {
            s_exact_frames++;
            s_window_bytes += i;
            return i;
        }
    }
    {
        static unsigned int eoi_reports;
        if (eoi_reports++ < 6u)
            melee_vita_log_warn("[THP] no EOI marker within packed=%u", (unsigned) packed);
    }
    return 0u;
}
static void report_timing(void)
{
    static unsigned int frames;
    if ((++frames % 60u) != 0u) return;
    melee_vita_log_info(
        "[THP] main=%.1fms worker=%.1fms (stage=%.1f bridge=%.1f decode=%.1f "
        "tile=%.1f copy=%.1f) ok=%u lost=%u portable=%u sized=%u/%u",
        s_main_us / 60.0 / 1000.0, s_worker_us / 60.0 / 1000.0,
        s_stage_us / 60.0 / 1000.0, s_bridge_us / 60.0 / 1000.0,
        s_decode_us / 60.0 / 1000.0, s_tile_us / 60.0 / 1000.0,
        s_copy_us / 60.0 / 1000.0, s_codec_frames, s_lost_frames,
        s_fallback_frames, s_exact_frames, s_scanned_frames);
    s_main_us = s_worker_us = s_stage_us = s_bridge_us = s_decode_us = 0;
    s_tile_us = s_copy_us = 0;
    s_codec_frames = s_fallback_frames = s_lost_frames = 0;
    s_window_bytes = 0;
    s_exact_frames = s_scanned_frames = 0;
}

void pc_thp_decode_frame(const void* jpeg, void* tile_y, void* tile_u,
                         void* tile_v)
{
    static unsigned int failure_count;
    static unsigned int success_count;
    const SceUInt64 start = sceKernelGetProcessTimeWide();
    const size_t payload = frame_window(jpeg);
    int produced = 0;

    if (tile_y == NULL || tile_u == NULL || tile_v == NULL) return;
    check_resume_reset();
    if (s_worker_stalled) (void) try_recover_stalled_worker();

    /* Collect any in-flight worker frame FIRST (bounded wait; fall back cleanly to SW on
     * HW stall) so decode_thread is strictly serialized with main-thread codec/buffer touches. */
    if (s_pending && !s_worker_stalled) {
        SceUInt timeout = THP_DONE_TIMEOUT_US;
        const int rc = sceKernelWaitSema(s_done_sema, 1, &timeout);
        if (rc < 0) {
            const s32 sw_res = jpeg != NULL ? THPVideoDecode(jpeg, tile_y, tile_u, tile_v, NULL) : -1;
            s_worker_stalled = 1;
            s_fallback_frames++;
            melee_vita_log_warn("[THP] worker wait timed out (0x%08x); falling back to software until worker recovers",
                                (unsigned) rc);
            s_main_us += sceKernelGetProcessTimeWide() - start;
            report_timing();
            if (sw_res == 0) melee_hd_renderer_textures_dirty();
            return;
        }
        s_pending = 0;
        if (s_worker_result) {
            const SceUInt64 t0 = sceKernelGetProcessTimeWide();
            const size_t y_copy = (s_dst_y_size != 0u && s_dst_y_size < s_hold_y_size)
                                      ? s_dst_y_size : s_hold_y_size;
            const size_t uv_copy = (s_dst_uv_size != 0u && s_dst_uv_size < s_hold_uv_size)
                                       ? s_dst_uv_size : s_hold_uv_size;
            memcpy(tile_y, s_hold_y, y_copy);
            memcpy(tile_u, s_hold_u, uv_copy);
            memcpy(tile_v, s_hold_v, uv_copy);
            s_copy_us += sceKernelGetProcessTimeWide() - t0;
            produced = 1;
            s_codec_frames++;
        } else {
            s_lost_frames++;
            if (failure_count++ < 8)
                melee_vita_log_warn("[THP] worker produced no frame (%u bytes)",
                                    (unsigned) s_staged_size);
        }
    }

    /* Once the codec is carrying the movie, a frame it cannot measure is
     * dropped rather than handed to the portable decoder: 130 ms on the main
     * thread costs more in stutter and lost audio sync than a repeat does. */
    if (payload == 0u && s_hw_ready == 1 && !s_worker_stalled) {
        s_lost_frames++;
        s_main_us += sceKernelGetProcessTimeWide() - start;
        report_timing();
        if (produced) {
            if (success_count++ == 0)
                melee_vita_log_info("[THP] first video frame decoded");
            melee_hd_renderer_textures_dirty();
        }
        return;
    }

    if (payload == 0u || s_worker_stalled || s_hw_ready == 0 || !prime_codec(jpeg, payload) ||
        !pipeline_start()) {
        if (produced) {
            s_lost_frames++;
            s_main_us += sceKernelGetProcessTimeWide() - start;
            report_timing();
            if (success_count++ == 0)
                melee_vita_log_info("[THP] first video frame decoded");
            melee_hd_renderer_textures_dirty();
            return;
        }
        {
            const s32 result = jpeg != NULL ? THPVideoDecode(jpeg, tile_y, tile_u, tile_v, NULL) : -1;
            s_fallback_frames++;
            s_main_us += sceKernelGetProcessTimeWide() - start;
            report_timing();
            if (result != 0) {
                if (failure_count++ < 8)
                    melee_vita_log_warn("[THP] decode failed: %d", result);
                return;
            }
            melee_hd_renderer_textures_dirty();
            return;
        }
    }

    /* Hand over the new one. */
    {
        const SceUInt64 t0 = sceKernelGetProcessTimeWide();
        memcpy(s_staged, jpeg, payload);
        s_staged_size = payload;
        s_stage_us += sceKernelGetProcessTimeWide() - t0;
    }
    s_pending = 1;
    sceKernelSignalSema(s_work_sema, 1);

    s_main_us += sceKernelGetProcessTimeWide() - start;
    report_timing();
    if (produced) {
        if (success_count++ == 0)
            melee_vita_log_info("[THP] first video frame decoded");
        melee_hd_renderer_textures_dirty();
    }
}

void pc_thp_decode_still(const void* jpeg, uint32_t size, int w, int h,
                         void* y, void* u, void* v)
{
    unsigned int saved_w, saved_h;
    size_t saved_dst_y, saved_dst_uv;
    size_t dst_y, dst_uv;
    int ok = 0;

    if (jpeg == NULL || size < 4u || size > THP_MAX_JPEG ||
        w <= 0 || h <= 0 || !valid_codec_dims((unsigned int) w, (unsigned int) h) ||
        y == NULL || u == NULL || v == NULL) {
        melee_vita_log_warn("[THP] still decode rejected invalid args (%dx%d, %u bytes)",
                            w, h, (unsigned) size);
        return;
    }

    dst_y = (size_t) w * (size_t) h;
    dst_uv = dst_y >> 2u;
    check_resume_reset();

    /* Collect any pending async movie decode and recreate codec cleanly for this still. */
    if (drain_worker()) {
        destroy_codec();

        saved_w = s_movie_width;
        saved_h = s_movie_height;
        saved_dst_y = s_dst_y_size;
        saved_dst_uv = s_dst_uv_size;
        s_movie_width = (unsigned int) w;
        s_movie_height = (unsigned int) h;
        s_dst_y_size = dst_y;
        s_dst_uv_size = dst_uv;

        if (prime_codec(jpeg, (size_t) size)) {
            ok = decode_with_codec(jpeg, (size_t) size,
                                   s_hold_y, s_hold_y_size,
                                   s_hold_u, s_hold_uv_size,
                                   s_hold_v, s_hold_uv_size);
            if (ok) {
                const size_t y_copy = dst_y < s_hold_y_size ? dst_y : s_hold_y_size;
                const size_t uv_copy = dst_uv < s_hold_uv_size ? dst_uv : s_hold_uv_size;
                memcpy(y, s_hold_y, y_copy);
                memcpy(u, s_hold_u, uv_copy);
                memcpy(v, s_hold_v, uv_copy);
            }
        }

        /* Tear down the still codec so subsequent movies always probe their own size. */
        destroy_codec();
        s_movie_width = saved_w;
        s_movie_height = saved_h;
        s_dst_y_size = saved_dst_y;
        s_dst_uv_size = saved_dst_uv;
    }

    if (!ok) {
        ok = THPVideoDecode(jpeg, y, u, v, NULL) == 0;
    }
    if (ok) {
        melee_vita_log_info("[THP] decoded still image (%dx%d, %u bytes)",
                            w, h, (unsigned) size);
        melee_hd_renderer_textures_dirty();
    } else {
        melee_vita_log_warn("[THP] still image decode failed (%dx%d, %u bytes)",
                            w, h, (unsigned) size);
    }
}

void pc_thp_decode_frame_sync(const void* jpeg, void* tile_y, void* tile_u,
                              void* tile_v)
{
    const size_t payload = frame_window(jpeg);
    int result = 0;

    if (tile_y == NULL || tile_u == NULL || tile_v == NULL) return;
    check_resume_reset();
    if (s_worker_stalled) (void) try_recover_stalled_worker();

    if (drain_worker() && payload != 0u && s_hw_ready != 0 &&
        prime_codec(jpeg, payload))
    {
        result = decode_with_codec(jpeg, payload,
                                   s_hold_y, s_hold_y_size,
                                   s_hold_u, s_hold_uv_size,
                                   s_hold_v, s_hold_uv_size);
        if (result) {
            const size_t y_copy = (s_dst_y_size != 0u && s_dst_y_size < s_hold_y_size)
                                      ? s_dst_y_size : s_hold_y_size;
            const size_t uv_copy = (s_dst_uv_size != 0u && s_dst_uv_size < s_hold_uv_size)
                                       ? s_dst_uv_size : s_hold_uv_size;
            memcpy(tile_y, s_hold_y, y_copy);
            memcpy(tile_u, s_hold_u, uv_copy);
            memcpy(tile_v, s_hold_v, uv_copy);
        }
    }
    if (!result) {
        result = THPVideoDecode(jpeg, tile_y, tile_u, tile_v, NULL) == 0;
    }
    if (result) {
        melee_vita_log_info("[THP] decoded one-shot frame synchronously");
        melee_hd_renderer_textures_dirty();
    } else {
        melee_vita_log_warn("[THP] one-shot frame decode failed");
    }
}
