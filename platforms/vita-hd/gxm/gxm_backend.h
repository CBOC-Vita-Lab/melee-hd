// Interface between the Melee HD Vita platform host (vgx_host_gxm_hd.cpp) and the direct-GXM vgx back end (platforms/vita-hd/gxm/).
// Plain C ABI so C or C++ platform code can call it cleanly without pulling in internal GXM headers.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// Runs on the display queue thread right before sceDisplaySetFrameBuf: draw CPU overlays straight into the A8B8G8R8 buffer.
typedef void (*MlGxmDisplayHook)(void* framebuffer_base, int width, int height, int stride_pixels);

// Action returned by MlGxmConfig::pre_present_cb on the render thread at CMD_COPY_DISP.
enum {
    ML_GXM_PRESENT_NORMAL = 0,       // present the 3D EFB (direct flip or display scene)
    ML_GXM_PRESENT_DROP = 1,         // drop present (boot UI, display stalled, or active lag governor drop)
    ML_GXM_PRESENT_HOLD = 2,         // prewarm hold: flush GPU work without queuing a display swap
    ML_GXM_PRESENT_OVERLAY = 3,      // present CPU RGBA8888 overlay (or black if pixels == NULL)
};

typedef struct MlGxmOverlayDesc {
    const void* pixels;              // RGBA8888 tightly packed (or NULL for solid black)
    int width, height, stride_bytes;
    int full_width;                  // 0 = aspect pillarbox, 1 = 16:9 cover crop
} MlGxmOverlayDesc;

typedef struct MlGxmConfig {
    uint32_t struct_size;            // sizeof(MlGxmConfig), set by ml_gxm_config_defaults
    int display_width, display_height;   // 960 x 544
    int render_width, render_height;     // EFB render target size; 0 = display size
    int msaa;                        // 1 = off, 2 = MSAA 2x (default), 4 = MSAA 4x
    int tier_4x;                     // 1 = over msaa 2: scenes with GPU time to spare run at 4x (ml_gxm_set_autoq(1), gxm_msaa_policy.h); 6 MB of video memory
    int vsync_interval;              // 0 = Melee host gates flips via display_taken_cb (default), 1 = 60 Hz wait, 2 = 30 Hz wait
    int display_buffers;             // 2 (Low Latency / online) or 3 (Auto 60 / Max Quality, default)
    uint32_t cdram_mb;               // size of the CDRAM pool (textures, render targets, display buffers); 0 = default 100
    uint32_t lpddr_mb;               // size of the GPU-mapped LPDDR pool (static vertex/index buffers, rings); 0 = default 40
    uint32_t param_buffer_mb;        // GXM parameter buffer; 0 = 16
    uint32_t vertex_ring_kb;         // sceGxm context vertex ring (default uniform buffers); 0 = 4096
    uint32_t fragment_ring_kb;       // 0 = 2048
    uint32_t dyn_vertex_mb;          // per frame-in-flight ring for vertices/indices; 0 = 6
    const char* shader_pack_path;    // read-only pre-harvested pack in the VPK, e.g. "app0:shaderpack/melee-hd.gxp" (NULL = none)
    const char* shader_cache_path;   // writable cache on memory card, e.g. "ux0:data/melee-hd/gxm_shaders.gxc" (NULL = no cache)
    const char* shacccg_path;        // NULL = system default ("ur0:data/external/libshacccg.suprx")
    int compile_shaders;             // 1 = compile missing shaders with libshacccg (default); 0 = pack/cache only
    int harvest_log;                 // 1 = log every compiled shader's hash + key to <shader_cache_path>.log
    MlGxmDisplayHook display_hook;   // may be NULL
    void (*log)(const char* line);   // NULL = stderr
    uint32_t min_texture_headroom_mb; // MSAA gate: CDRAM kept free for textures after fixed surfaces [40]
    int uniform_ring_cdram;           // 0 = [1]: uniform rings in CDRAM (fallback LPDDR); 2 = force LPDDR
    int perf_level;                   // 0 = [1] (test builds; -1 in MELEE_VITA_RELEASE); -1 = off
    int perf_log_frames;              // 0 = [300]: one "[gxm-perf]" line per N pictures
    const char* sizing_path;          // e.g. "ux0:data/melee-hd/gxm_sizing.txt"; NULL = beside shader_cache_path
    int disable_swap;                 // 1 = disable EFB swap-instead-of-copy
    int disable_sort;                 // 1 = disable opaque draw sorting & HSR AT reorder
    int disable_merge;                // 1 = disable merging of consecutive compatible draws
    int disable_precompute;           // 1 = disable sceGxmDrawPrecomputed for static buffers
    int (*present_filter)(void);      // display queue thread (4 KiB stack: read a flag, nothing else; no files, no logs): non-zero = boot UI owns display, drop frame
    void (*display_taken_cb)(void* framebuffer_base); // display queue thread: right before sceDisplaySetFrameBuf (melee_pace_display_gate + lag governor)
    int (*pre_present_cb)(uint32_t tag, void* tag_ptr, MlGxmOverlayDesc* out_overlay); // render thread at CMD_COPY_DISP: returns ML_GXM_PRESENT_*
    void (*post_present_cb)(int direct_flip); // render thread right after display queue entry is added
    void (*shader_compiled_hook)(uint32_t total); // render/worker: libshacccg compiled another shader
    const char* miss_log_path;        // test builds: first miss of each shader against pack
    void (*cache_flush)(const void* p, uint32_t bytes); // kubridge cache write-back for GXM_ARENA=1
} MlGxmConfig;

void ml_gxm_config_defaults(MlGxmConfig* cfg);
int  ml_gxm_init(const MlGxmConfig* cfg);           // 0 on success, negative on error (-1: stub; -2: sceGxm failed; -3: no shader compiler/pack)
void ml_gxm_begin_frame(void);
void ml_gxm_present(void);                          // re-queue the last displayed picture
void ml_gxm_wait_idle(void);                        // sceGxmFinish + display queue drained
void ml_gxm_set_display_rect(int x, int y, int w, int h);
void ml_gxm_set_autoq(int on);                        // the multisampling: 0 fixed (never 4x), 1 4x only where it cannot cost the 60 pictures a second, 2 holds 4x unless it is too heavy
void ml_gxm_scene_match(int stage, int players, int items);   // game thread: a match begins (its multisampling is remembered by this)
void ml_gxm_scene_screen(int kind);                   // game thread: any other scene begins
void ml_gxm_shutdown(void);
int  ml_gxm_precompile_dump(const char* dump_path, void (*progress)(uint32_t done, uint32_t total));
int  ml_gxm_export_pack(const char* pack_path);

typedef struct MlGxmInfo {
    uint64_t frames_presented;
    uint32_t shaders_compiled, shaders_from_cache, shaders_from_pack, shader_compile_failures;
    uint32_t pipelines_vertex, pipelines_fragment;
    uint32_t draws_last_frame, scenes_last_frame, draws_skipped_last_frame;
    uint32_t cdram_used_kb, lpddr_used_kb;
    float    gpu_wait_ms_last;
    float    cpu_ms_last, cpu_ms_avg, cpu_ms_max;
    float    gpu_ms_last, gpu_ms_avg, gpu_ms_max;
    uint32_t uploads_last_frame, upload_kb_last_frame;
    uint32_t merged_draws_last_frame, precomputed_draws_last_frame, sorted_draws_last_frame;
    uint32_t uniform_vertex_kb_last_frame, uniform_fragment_kb_last_frame;
    uint32_t cdram_free_kb;
    int      msaa_active;
    uint32_t swaps_total, copies_total;
} MlGxmInfo;
void ml_gxm_get_info(MlGxmInfo* out);

typedef struct MlGxmWait {
    uint32_t fence_waits, fence_us, fence_max_us, idle_waits, idle_us, frames;
} MlGxmWait;
void ml_gxm_wait_counters(MlGxmWait* out);
int  ml_gxm_is_active(void);
const void* ml_gxm_last_shown(int* w, int* h, int* stride_px);
void ml_gxm_stage_us(uint32_t* back_end, uint32_t* gpu, uint32_t* gpu_pics);

// Power suspend / LiveArea resume lifecycle hooks (callback-safe; drained on render thread in CoreBeginFrame).
void ml_gxm_on_power_suspend(void);
void ml_gxm_on_power_resume(void);
int  ml_gxm_is_power_suspended(void);
int  ml_gxm_scene_open(void);

#ifdef __cplusplus
}
#endif
