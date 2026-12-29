#include <stdlib.h>
#include <sysdolphin/baselib/matrk.h>
#include <sysdolphin/baselib/tobj.h>
#include <sysdolphin/baselib/tev.h>
#include "lbrefract.h"

#include <math.h>
#include <placeholder.h>
#include <string.h>

#include "lbarchive.h"
#include "types.h"
#include <melee/pl/forward.h>
#include <melee/pl/player.h>
#include <dolphin/gx/GXBump.h>
#include <dolphin/gx/GXEnum.h>
#include <dolphin/gx/GXGeometry.h>
#include <dolphin/gx/GXLighting.h>
#include <dolphin/gx/GXPixel.h>
#include <dolphin/gx/GXTev.h>
#include <dolphin/gx/GXTexture.h>
#include <dolphin/gx/GXTransform.h>
#include <dolphin/os/OSCache.h>
#include <sysdolphin/baselib/class.h>
#include <sysdolphin/baselib/cobj.h>
#include <sysdolphin/baselib/debug.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/memory.h>
#include <sysdolphin/baselib/pobj.h>
#include <sysdolphin/baselib/skin_gpu.h>
#include <sysdolphin/baselib/state.h>
#ifdef TARGET_PC
#include "pc/widescreen.h"
#include <melee/ft/inlines.h>
#include <melee/ft/types.h>
#include <melee/gr/forward.h>
#include <melee/gr/ground.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/hsdguard.h>
#endif

/* 022650 */ static void fn_80022650(void);
/* 022940 */ static void fn_80022940(void);

static struct lbl_804336D0_t {
    int refractionUserCount;
    void* image_ptr;
    HSD_ImageDesc* imagedesc;
    HSD_TObj** tobj_list;
    Mtx texture_mtx;
} lbl_804336D0;

static struct refract_data_t* refract_data;

static inline void lbRefract_WriteTexCoord(lbRefract_CallbackData* cb, s32 row,
                                           u32 col, f32 y, f32 x, f32 param0)
{
    u32 y_tex = 127.0f * (y * param0) + 128.0f;
    ((void (*)(lbRefract_CallbackData*, s32, s32, s32, s32, u32,
               u32)) cb->callback0)(cb, row, col, 0, 0, y_tex,
                                    127.0f * (x * param0) + 128.0f);
}

/// @todo reconcile with MSL fmodf
static inline float my_fmodf(float a, float b)
{
    s64 quotient;
    float fb, fa;

    fa = fabsf(a);
    fb = fabsf(b);

    if (fb > fa) {
        return a;
    }
    quotient = a / b;
    return a - b * quotient;
}

static void lbRefract_80021CE8(lbRefract_CallbackData* cb, s32 arg1)
{
    int param_idx = arg1 * 2;
    float x_step = 2.0f / (cb->width - 1);
    float y_step = 2.0f / (cb->height - 1);
    int row, col;
    float y = -1.0f;
    f32 param0;

    PAD_STACK(12);

    for (row = 0; row < cb->height; row++) {
        float x = -1.0f;
        float y_sq = y * y;
        for (col = 0; col < cb->width; col++) {
            float dist = sqrtf(x * x + y_sq);
            if (dist > 1.0f) {
                dist = 1.0f;
            }
            param0 = DP(DiscF32, refract_data->x4)[param_idx].v;
            if (param0) {
                param0 = dist * my_fmodf(dist, param0);
            } else {
                param0 = dist;
            }
            param0 *= DP(DiscF32, refract_data->x4)[param_idx + 1].v;
            if (param0 > 1.0f) {
                param0 = 1.0f;
            }
            lbRefract_WriteTexCoord(cb, col, row, y, x, param0);
            x += x_step;
        }
        y += y_step;
    }
    DCFlushRange(cb->buffer, cb->buffer_size);
}

/// @brief Write IA4 texture coordinate to refraction buffer.
static void lbRefract_WriteTexCoordIA4(lbRefract_CallbackData* data, u32 row,
                                       u32 col, u32 arg3, u8 arg4,
                                       u8 intensity, u8 alpha)
{
    u32 r_ = row >> 2;

    u32 c_ = col >> 2;
    u8(*base)[2] =
        (void*) ((u8*) data->buffer + c_ * data->row_stride + r_ * 32);
    row &= 3;
    col &= 3;
    base[row + col * 4][0] = alpha;
    base[row + col * 4][1] = intensity;
}

static void fn_80021F70(lbRefract_CallbackData* data, u32 row, u32 col, u8 r,
                        u8 g, u32 b)
{
    u16* base;
    s32 offset;
    u32 r_ = row >> 2;
    u32 c_ = col >> 2;
    base = (u16*) ((u8*) data->buffer + c_ * data->row_stride + r_ * 32);
    row &= 3;
    col &= 3;
    offset = (row + col * 4);
    base[offset] = (b / 8) | ((g * 8 & 0x7E0 & ~0xF800) | ((r << 8) & 0xF800));
}

static void fn_80021FB4(lbRefract_CallbackData* data, u32 row, u32 col,
                        u8 arg6, u8 arg7, u8 arg8, u8 arg9)
{
    u32 r_ = row >> 2;
    u32 c_ = col >> 2;
    u8(*base)[2] =
        (void*) ((u8*) data->buffer + c_ * data->row_stride + r_ * 64);
    row &= 3;
    col &= 3;
    base[row + col * 4][0] = arg9;
    base[row + col * 4][1] = arg6;
    base[row + col * 4 + 16][0] = arg7;
    base[row + col * 4 + 16][1] = arg8;
}

static void fn_80021FF8(lbRefract_CallbackData* data, u32 row, u32 col,
                        s32* arg3, s32* arg4, s32* arg5, s32* arg6)
{
    u8* base;
    int offset;

    {
        u32 r = row >> 2;
        u32 c = col >> 2;
        base = (u8*) data->buffer + c * data->row_stride + r * 32;
    }
    row &= 3;
    col &= 3;
    offset = (row + col * 4) * 2;
    if (arg3 != NULL) {
        *arg3 = 0xFF;
    }
    if (arg4 != NULL) {
        *arg4 = 0xFF;
    }
    if (arg5 != NULL) {
        *arg5 = base[offset + 1];
    }
    if (arg6 != NULL) {
        *arg6 = base[offset];
    }
}

static void fn_8002206C(lbRefract_CallbackData* data, s32 row, u32 col,
                        s32* arg3, s32* arg4, s32* arg5, s32* arg6)
{
    u16* base;
    s32 offset;
    u16 pixel;
    s32 val;

    {
        u32 r = row & ~3;
        u32 c = col & ~3;
        base = (u16*) ((u8*) data->buffer + c / 4 * data->row_stride + r * 8);
    }
    row &= 3;
    col &= 3;
    pixel = base[row + col * 4];
    if (arg6 != NULL) {
        *arg6 = 0xFF;
    }
    if (arg3 != NULL) {
        if (((pixel >> 8) & 0xF8) | (pixel & 0x8000)) {
            val = 7;
        } else {
            val = 0;
        }
        *arg3 = val;
    }
    if (arg4 != NULL) {
        if (((pixel >> 3) & 0xFC) | (pixel & 0x400)) {
            val = 3;
        } else {
            val = 0;
        }
        *arg4 = val;
    }
    if (arg5 != NULL) {
        if (pixel & 0xF8) {
            val = 7;
        } else {
            val = 0;
        }
        *arg5 = val;
    }
}

/// @brief Read RGBA8 texture coordinate addresses from refraction buffer.
static void lbRefract_ReadTexCoordRGBA8(lbRefract_CallbackData* data, u32 row,
                                        u32 col, u32* out_r, u32* out_g,
                                        u32* out_b, u32* out_a)
{
    int offset;

    u8* base;

    {
        u32 r = row >> 2;
        u32 c = col >> 2;
        base = (u8*) data->buffer + c * data->row_stride + r * 64;
    }
    row &= 3;
    col &= 3;
    offset = (row + col * 4) * 2;

    if (out_a != NULL) {
        *out_a = base[offset];
    }
    if (out_r != NULL) {
        *out_r = base[offset + 1];
    }
    if (out_g != NULL) {
        *out_g = base[offset + 0x20];
    }
    if (out_b != NULL) {
        *out_b = base[offset + 0x21];
    }
}

/// @brief Initialize refraction callback data for a texture buffer.
/// @brief Initialize refraction callback data for a texture buffer.
/// @param data Callback data to initialize.
/// @param buffer Base address of texture buffer.
/// @param format Texture format (3=IA4, 4=IA8, 6=RGBA8).
/// @param width Texture width in pixels.
/// @param height Texture height in pixels.
/// @return 0 on success, -1 if format is unsupported.
static int lbRefract_8002219C(lbRefract_CallbackData* data, void* buffer,
                              s32 format, u32 width, u32 height)
{
    data->buffer = buffer;

    data->format = format;
    data->width = width;
    data->height = height;
    data->buffer_size = GXGetTexBufferSize(width, height, format, 0, 0);
    switch (format) {
    case GX_TF_IA8:
        data->callback0 = lbRefract_WriteTexCoordIA4;
        data->callback1 = fn_80021FF8;
        data->row_stride = (width * 8) & 0xFFFFFFE0;
        break;
    case GX_TF_RGB565:
        data->callback0 = fn_80021F70;
        data->callback1 = fn_8002206C;
        data->row_stride = (width * 8) & 0xFFFFFFE0;
        break;
    case GX_TF_RGBA8:
        data->callback0 = fn_80021FB4;
        data->callback1 = lbRefract_ReadTexCoordRGBA8;
        data->row_stride = (width * 16) & 0xFFFFFFC0;
        break;
    case GX_TF_RGB5A3:
    default:
        return -1;
    }
    return 0;
}

Mtx texture_mtx = {
    { +0.5F, +0.0F, +0.0F, +0.5F },
    { +0.0F, -0.5F, +0.0F, +0.5F },
    { +0.0F, +0.0F, +0.0F, +1.0F },
};

float texture_offset[2][3] = {
    { -0.5F, +0.0F, +0.0F },
    { +0.0F, -0.5F, +0.0F },
};

HSD_ImageDesc imagedesc0 = { 0, 0, 0, 4, 0, 0.0F, 0.0F };
HSD_TexLODDesc loddesc0 = { 1, 0.0F, 1, 1, 0 };

HSD_TObjDesc tobjdesc0 = {
    0,
    0,
    0,
    0,
    { 0.0F, 0.0F, 0.0F },
    { 1.0F, 1.0F, 1.0F },
    { 0.0F, 0.0F, 0.0F },
    0,
    0,
    1,
    1,
    0x83,
    1.0F,
    1,
    0,
    0,
    0,
    0,
};

HSD_ImageDesc imagedesc1 = { 0, 0, 0, 3, 0, 0.0F, 0.0F };
HSD_TexLODDesc loddesc1 = { 1, 0.0F, 1, 1, 0 };

HSD_TObjDesc tobjdesc1 = {
    0,
    0,
    1,
    1,
    { 0.0F, 0.0F, 0.0F },
    { 1.0F, 1.0F, 1.0F },
    { 0.0F, 0.0F, 0.0F },
    0,
    0,
    1,
    1,
    0x81,
    1.0F,
    1,
    0,
    0,
    0,
    0,
};

/* Melee HD: default (mode 2) uses a fixed 320x240 refraction copy target (480x272 on Vita: 4x fewer pixels and 4x less
 * CDRAM than 640x480 / 960x544, zero FBO reallocation) fed by a tight 320x240 1:1 EFB sub-rectangle centered on the
 * cloaked fighter(s)' projected bounding box (preserving full native HD sharpness on the fighter) with automatic
 * fallback to a full-screen 640x480 2:1 (mip=1) copy into the same 320x240 target when multiple cloaked fighters
 * span wider than a single window or clip the near plane.
 * MELEE_REFRACT_FULL=0 forces legacy GameCube 320x240 full-screen mip=1; MELEE_REFRACT_FULL=1 forces legacy 640x480. */
static int s_refractMode = -1;
static GXBool s_copy_mip = 1;
static int lbRefract_Mode(void)
{
    if (s_refractMode < 0) {
        const char* e = getenv("MELEE_REFRACT_FULL");
        if (e != NULL && e[0] == '1') {
            s_refractMode = 1;
        } else if (e != NULL && e[0] == '0') {
            s_refractMode = 0;
        } else {
            s_refractMode = 2;
        }
    }
    return s_refractMode;
}
#define MELEE_HD_REFRACT_W (lbRefract_Mode() == 1 ? 640 : 320)
#define MELEE_HD_REFRACT_H (lbRefract_Mode() == 1 ? 480 : 240)

void lbRefract_800222A4(void)
{
    int const image_width = MELEE_HD_REFRACT_W;
    int const image_height = MELEE_HD_REFRACT_H;

    lbRefract_CallbackData cb;
    size_t i;
    void* buf;
    PAD_STACK(4);

    lbl_804336D0.refractionUserCount = 0;
    lbArchive_LoadSymbols("LbRf.dat", &refract_data, "lbRefData", NULL);
    {
        size_t buf_size =
            GXGetTexBufferSize(image_width, image_height, GX_TF_RGB565, 0, 0);
        lbl_804336D0.image_ptr = HSD_MemAlloc(buf_size);
        memset(lbl_804336D0.image_ptr, 0, buf_size);
    }
    lbl_804336D0.tobj_list =
        HSD_MemAlloc(refract_data->x0 * sizeof(HSD_TObj*));
    lbl_804336D0.imagedesc =
        HSD_MemAlloc(refract_data->x0 * sizeof(HSD_ImageDesc));
    DP_SET(tobjdesc1.next, &tobjdesc0);
    DP_SET(tobjdesc1.lod, &loddesc1);
    DP_SET(tobjdesc0.imagedesc, &imagedesc0);
    DP_SET(tobjdesc0.lod, &loddesc0);

    for (i = 0; i < refract_data->x0; i++) {
        buf = HSD_MemAlloc(GXGetTexBufferSize(32, 32, GX_TF_IA8, 0, 0));
        lbRefract_8002219C(&cb, buf, GX_TF_IA8, 32, 32);
        lbRefract_80021CE8(&cb, i);

        HSD_MatTouch(&lbl_804336D0.imagedesc[i]);
        HSD_MatTouch(&imagedesc0);
        lbl_804336D0.imagedesc[i] = imagedesc0;
        DP_SET(tobjdesc1.imagedesc, &lbl_804336D0.imagedesc[i]);
        lbl_804336D0.tobj_list[i] = HSD_TObjLoadDesc(&tobjdesc1);

        DP_SET(imagedesc0.image_ptr, lbl_804336D0.image_ptr);
        imagedesc0.format = GX_TF_RGB565;
        imagedesc0.width = image_width;
        imagedesc0.height = image_height;

        DP_SET(lbl_804336D0.imagedesc[(s32) i].image_ptr, buf);
        lbl_804336D0.imagedesc[(s32) i].format = GX_TF_IA8;
        lbl_804336D0.imagedesc[(s32) i].width = 32;
        lbl_804336D0.imagedesc[(s32) i].height = 32;
    }
}

static void lbRefract_BuildLightMtx(HSD_CObj* cobj, Mtx out, f32 scaleS,
                                    f32 scaleT, f32 transS, f32 transT)
{
#ifdef TARGET_PC
    /* The frame this matrix will sample was submitted with its horizontal
     * projection row divided by the presentation scale, so the lookup has to
     * be built from the widened projection, not from the camera's stored 4:3
     * one -- otherwise every sample is displaced by s about the frame centre.
     */
    f32 s = pc_widescreen_cobj_scale(cobj);
    f32 left, right;
#endif

    switch (HSD_CObjGetProjectionType(cobj)) {
    case PROJ_PERSPECTIVE:
#ifdef TARGET_PC
        MTXLightPerspective(out, cobj->projection_param.perspective.fov,
                            cobj->projection_param.perspective.aspect * s,
                            scaleS, scaleT, transS, transT);
#else
        MTXLightPerspective(out, cobj->projection_param.perspective.fov,
                            cobj->projection_param.perspective.aspect, scaleS,
                            scaleT, transS, transT);
#endif
        break;
    case PROJ_FRUSTUM:
#ifdef TARGET_PC
        left = cobj->projection_param.frustum.left;
        right = cobj->projection_param.frustum.right;
        pc_widescreen_widen(s, 0.5f * (left + right), &left, &right);
        MTXLightFrustum(out, cobj->projection_param.frustum.top,
                        cobj->projection_param.frustum.bottom, left, right,
                        cobj->near, scaleS, scaleT, transS, transT);
#else
        MTXLightFrustum(out, cobj->projection_param.frustum.top,
                        cobj->projection_param.frustum.bottom,
                        cobj->projection_param.frustum.left,
                        cobj->projection_param.frustum.right, cobj->near,
                        scaleS, scaleT, transS, transT);
#endif
        break;
    case PROJ_ORTHO:
    default:
#ifdef TARGET_PC
        left = cobj->projection_param.ortho.left;
        right = cobj->projection_param.ortho.right;
        pc_widescreen_widen(s, 0.5f * (left + right), &left, &right);
        MTXLightOrtho(out, cobj->projection_param.ortho.top,
                      cobj->projection_param.ortho.bottom, left, right, scaleS,
                      scaleT, transS, transT);
#else
        MTXLightOrtho(out, cobj->projection_param.ortho.top,
                      cobj->projection_param.ortho.bottom,
                      cobj->projection_param.ortho.left,
                      cobj->projection_param.ortho.right, scaleS, scaleT,
                      transS, transT);
#endif
        break;
    }
}

/// @brief Copy framebuffer to refraction source texture.
void lbRefract_8002247C(HSD_CObj* cobj)
{
    if (lbl_804336D0.refractionUserCount == 0) {
        return;
    }

    lbRefract_BuildLightMtx(cobj, lbl_804336D0.texture_mtx, 0.5F, -0.5F, 0.5F,
                            0.5F);
}

/* Zero-EFB-split refraction ghost (MELEE_REFRACT_GHOST):
 * 0 / unset = off (full EFB copy refraction, default), 1 = on always, 2 = on in 3P/4P only. */
static int s_refractGhost = -1;
static bool lbRefract_GhostEnabled(void)
{
    int i;
    int count = 0;

    if (s_refractGhost < 0) {
        const char* e = getenv("MELEE_REFRACT_GHOST");
        if (e != NULL && e[0] == '1') {
            s_refractGhost = 1;
        } else if (e != NULL && e[0] == '2') {
            s_refractGhost = 2;
        } else {
            s_refractGhost = 0;
        }
    }
    if (s_refractGhost == 0) {
        return false;
    }
    if (s_refractGhost == 1) {
        return true;
    }
    for (i = 0; i < 6; i++) {
        if (Player_GetPlayerSlotType(i) != Gm_PKind_NA) {
            count++;
        }
    }
    return count >= 3;
}

/* The copy of the screen is read only while a cloaked fighter is drawn with it (ftmaterial.c, x2226_b5). The user count says more than that: it stays up in the
 * pictures of the end flicker that show the fighter as usual, and for the rest of the match when a second Cloaking Device is picked up while the first one
 * runs out (ftCo_800C88D4 counts it again, only one is taken back). */
static bool lbRefract_CopyWanted(void)
{
#ifdef TARGET_PC
    HSD_GObj* gobj;
    for (gobj = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_FIGHTER]; gobj != NULL; gobj = gobj->next) {
        if (GET_FIGHTER(gobj)->x2226_b5) {
            return true;
        }
    }
    return false;
#else
    return true;
#endif
}

#ifdef TARGET_PC
/* Project all cloaked fighters' world-space bounding boxes into 640x480 EFB
 * coordinates. If the union (+ 48 px refraction margin) fits within a 320x240
 * window, copy that 1:1 sub-rectangle into the fixed 320x240 target (mip=0)
 * for native HD sharpness at 1/4 the fill/VRAM cost; otherwise (or on Fountain
 * of Dreams, where mirrored floor reflections sample below the fighter) copy
 * the full 640x480 EFB with mip=1 into the same 320x240 target. Rendering-only. */
static void lbRefract_ComputeCopyRect(HSD_CObj* cobj, u16* out_x, u16* out_y,
                                      u16* out_w, u16* out_h, GXBool* out_mip)
{
    int mode = lbRefract_Mode();
    *out_x = 0;
    *out_y = 0;
    *out_w = 0x280;
    *out_h = 0x1E0;
    *out_mip = (mode == 1) ? 0 : 1;

    if (mode != 2 || cobj == NULL || stage_info.grkind == Gr_Kind_Izumi) {
        return;
    }

    {
        Mtx full_mtx;
        MtxPtr view = HSD_CObjGetViewingMtxPtrDirect(cobj);
        u32 proj_type = HSD_CObjGetProjectionType(cobj);
        f32 min_x = 640.0F, max_x = 0.0F;
        f32 min_y = 480.0F, max_y = 0.0F;
        int found = 0;
        HSD_GObj* gobj;

        lbRefract_BuildLightMtx(cobj, full_mtx, 0.5F, -0.5F, 0.5F, 0.5F);

        for (gobj = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_FIGHTER]; gobj != NULL;
             gobj = gobj->next)
        {
            Fighter* fp = GET_FIGHTER(gobj);
            f32 sc, wx[2], wy[2], wz[2];
            int ix, iy, iz;
            if (!fp->x2226_b5 || fp->invisible || fp->x221E_b5) {
                continue;
            }
            found = 1;
            sc = fmaxf(1.0F, fmaxf(fp->x34_scale.x, fp->x34_scale.y));
            wx[0] = fp->cur_pos.x - 28.0F * sc;
            wx[1] = fp->cur_pos.x + 28.0F * sc;
            wy[0] = fp->cur_pos.y - 24.0F * sc;
            wy[1] = fp->cur_pos.y + 38.0F * sc;
            wz[0] = fp->cur_pos.z - 18.0F * sc;
            wz[1] = fp->cur_pos.z + 18.0F * sc;

            for (ix = 0; ix < 2; ix++) {
                for (iy = 0; iy < 2; iy++) {
                    for (iz = 0; iz < 2; iz++) {
                        Vec3 wp = { wx[ix], wy[iy], wz[iz] };
                        Vec3 vp;
                        f32 s, t, q, px, py;
                        PSMTXMultVec(view, &wp, &vp);
                        if (proj_type != PROJ_ORTHO && -vp.z <= cobj->near) {
                            return;
                        }
                        s = full_mtx[0][0] * vp.x + full_mtx[0][1] * vp.y +
                            full_mtx[0][2] * vp.z + full_mtx[0][3];
                        t = full_mtx[1][0] * vp.x + full_mtx[1][1] * vp.y +
                            full_mtx[1][2] * vp.z + full_mtx[1][3];
                        q = full_mtx[2][0] * vp.x + full_mtx[2][1] * vp.y +
                            full_mtx[2][2] * vp.z + full_mtx[2][3];
                        if (q <= 1e-4F) {
                            return;
                        }
                        px = (s / q) * 640.0F;
                        py = (t / q) * 480.0F;
                        if (px < min_x) min_x = px;
                        if (px > max_x) max_x = px;
                        if (py < min_y) min_y = py;
                        if (py > max_y) max_y = py;
                    }
                }
            }
        }

        if (!found) {
            return;
        }

        min_x -= 48.0F;
        max_x += 48.0F;
        min_y -= 48.0F;
        max_y += 48.0F;
        if (min_x < 0.0F) min_x = 0.0F;
        if (max_x > 640.0F) max_x = 640.0F;
        if (min_y < 0.0F) min_y = 0.0F;
        if (max_y > 480.0F) max_y = 480.0F;

        if ((max_x - min_x) <= 316.0F && (max_y - min_y) <= 236.0F) {
            int sx = (int) floorf(0.5F * (min_x + max_x) - 160.0F);
            int sy = (int) floorf(0.5F * (min_y + max_y) - 120.0F);
            if (sx < 0) sx = 0;
            if (sx > 320) sx = 320;
            sx &= ~1;
            if ((f32) sx > min_x) {
                sx = ((int) floorf(min_x)) & ~1;
                if (sx < 0) sx = 0;
            }
            if ((f32) (sx + 320) < max_x) {
                sx = ((int) ceilf(max_x) - 320 + 1) & ~1;
                if (sx > 320) sx = 320;
            }

            if (sy < 0) sy = 0;
            if (sy > 240) sy = 240;
            sy &= ~1;
            if ((f32) sy > min_y) {
                sy = ((int) floorf(min_y)) & ~1;
                if (sy < 0) sy = 0;
            }
            if ((f32) (sy + 240) < max_y) {
                sy = ((int) ceilf(max_y) - 240 + 1) & ~1;
                if (sy > 240) sy = 240;
            }

            *out_x = (u16) sx;
            *out_y = (u16) sy;
            *out_w = 320;
            *out_h = 240;
            *out_mip = 0;
        }
    }
}
#endif

void lbRefract_80022560(void)
{
    if (lbl_804336D0.refractionUserCount != 0 && lbRefract_CopyWanted() && !lbRefract_GhostEnabled()) {
#ifdef TARGET_PC
        u16 sx, sy, sw, sh;
        GXBool mip;
        HSD_CObj* cobj = HSD_CObjGetCurrent();
        lbRefract_ComputeCopyRect(cobj, &sx, &sy, &sw, &sh, &mip);
        s_copy_mip = mip;
        if (cobj != NULL) {
            f32 u0 = (f32) sx / 640.0F;
            f32 du = (f32) sw / 640.0F;
            f32 v0 = (f32) sy / 480.0F;
            f32 dv = (f32) sh / 480.0F;
            lbRefract_BuildLightMtx(cobj, lbl_804336D0.texture_mtx, 0.5F / du,
                                    -0.5F / dv, (0.5F - u0) / du,
                                    (0.5F - v0) / dv);
        }
        GXSetTexCopySrc(sx, sy, sw, sh);
        GXSetTexCopyDst(MELEE_HD_REFRACT_W, MELEE_HD_REFRACT_H, 4, mip);
#else
        s_copy_mip = (lbRefract_Mode() == 1) ? 0 : 1;
        GXSetTexCopySrc(0, 0, 0x280, 0x1E0);
        GXSetTexCopyDst(MELEE_HD_REFRACT_W, MELEE_HD_REFRACT_H, 4, s_copy_mip);
#endif
        HSD_TObjCacheInvalidate();
        GXCopyTex(lbl_804336D0.image_ptr, 0);
        GXPixModeSync();
        GXInvalidateTexAll();
    }
}

/// @brief Reset TEV and indirect texture stages.
void lbRefract_800225D4(void)
{
    if (lbRefract_GhostEnabled()) {
        HSD_StateInvalidate(HSD_STATE_COLOR_CHANNEL | HSD_STATE_TEV_STAGE |
                            HSD_STATE_TEV_REGISTER | HSD_STATE_TEX_COORD_GEN |
                            HSD_STATE_RENDER_MODE);
        return;
    }
    GXSetTevDirect(0);
    GXSetNumIndStages(0);
    HSD_StateInvalidate(-1);
}

/// @brief Display DObj then reset TEV/indirect stages for refraction cleanup.
static void lbRefract_DObjDispReset(HSD_DObj* dobj, Mtx vmtx, Mtx pmtx,
                                    u32 rendermode)
{
    hsdDObj.disp(dobj, vmtx, pmtx, rendermode);

    if (lbRefract_GhostEnabled()) {
        HSD_StateInvalidate(HSD_STATE_COLOR_CHANNEL | HSD_STATE_TEV_STAGE |
                            HSD_STATE_TEV_REGISTER | HSD_STATE_TEX_COORD_GEN |
                            HSD_STATE_RENDER_MODE);
        return;
    }
    GXSetTevDirect(0);
    GXSetNumIndStages(0);
    HSD_StateInvalidate(HSD_STATE_ALL);
}

static HSD_DObjInfo dobj_info = { fn_80022650 };
static HSD_PObjInfo pobj_info = { fn_80022940 };

static void fn_80022650(void)
{
    hsdInitClassInfo(HSD_CLASS_INFO(&dobj_info), HSD_CLASS_INFO(&hsdDObj),
                     "refract_class_library", "refract_dobj",
                     sizeof(HSD_DObjInfo), sizeof(HSD_DObj));
    dobj_info.disp = lbRefract_DObjDispReset;
}

s32 lbRefract_PObjLoad(HSD_PObj* pobj, HSD_PObjDesc* desc)
{
    u8* display;
    s32 offset;
    s32 total_bytes;
    u8* ptr;
    s32 hi;
    s32 copied;
    s32 count;
    s32 ret;
    HSD_VtxDescList* verts;
    s32 last_offset;
    s32 pnmtx_offset;
    s32 stride;

    ret = hsdPObj.load(pobj, desc);
    if (ret != 0) {
        return ret;
    }

    if (!(HSD_PObjGetFlags(pobj) & 0x2000)) {
        return 0;
    }

    verts = pobj->verts;
    stride = 0;
    pnmtx_offset = -1;
    last_offset = -1;

    while (verts != NULL && verts->attr != GX_VA_NULL) {
        switch (verts->attr) {
        case GX_VA_TEX0MTXIDX:
        case GX_VA_TEX1MTXIDX:
        case GX_VA_TEX2MTXIDX:
        case GX_VA_TEX3MTXIDX:
        case GX_VA_TEX4MTXIDX:
        case GX_VA_TEX5MTXIDX:
        case GX_VA_TEX6MTXIDX:
        case GX_VA_TEX7MTXIDX:
            last_offset = stride;
            stride++;
            break;
        case GX_VA_PNMTXIDX:
            pnmtx_offset = stride;
            stride++;
            break;
        case GX_VA_TEX0:
        case GX_VA_TEX1:
        case GX_VA_TEX2:
        case GX_VA_TEX3:
        case GX_VA_TEX4:
        case GX_VA_TEX5:
        case GX_VA_TEX6:
        case GX_VA_TEX7:
        case GX_VA_POS:
        case GX_VA_NRM:
            if (verts->attr_type == GX_INDEX16) {
                stride += 2;
            } else {
                stride++;
            }
            break;
        case GX_VA_CLR0:
        case GX_VA_CLR1:
            switch (verts->attr_type) {
            case GX_INDEX16:
                stride += 2;
                break;
            case GX_INDEX8:
                stride++;
                break;
            default:
                switch (verts->comp_type) {
                case GX_RGB565:
                case GX_RGBA4:
                    stride += 2;
                    break;
                case GX_RGB8:
                case GX_RGBA6:
                    stride += 3;
                    break;
                case GX_RGBX8:
                    stride += 4;
                    break;
                default:
                    break;
                }
                break;
            }
            break;
        default:
            break;
        }
        verts++;
    }

    if (pnmtx_offset == -1 || last_offset < 2) {
        return 0;
    }

    display = pobj->display;
    offset = 0;
    total_bytes = pobj->n_display << 5;
    while (offset < total_bytes) {
        if ((display[offset++] & 0xF8) == 0) {
            break;
        }

        ptr = display + offset;
        hi = ptr[0];
        count = hi << 8;
        count |= ptr[1];
        offset += 2;

        for (copied = 0; copied < count; copied++) {
            display[offset + last_offset] = display[offset + pnmtx_offset];
            offset += stride;
        }
    }

    DCFlushRange(display, total_bytes);

    return 0;
}

static void fn_80022940(void)
{
    hsdInitClassInfo(HSD_CLASS_INFO(&pobj_info), HSD_CLASS_INFO(&hsdPObj),
                     "refract_class_library", "refract_pobj",
                     sizeof(HSD_PObjInfo), sizeof(HSD_PObj));
    pobj_info.load = lbRefract_PObjLoad;
}

void lbRefract_80022998(HSD_MObj* mobj, u32 rendermode, s32 arg2)
{
    u64 write_z;
    GXCompare compare;

#ifdef MELEE_SKIN_GPU
    melee_skin_gpu_reset_mode();
#endif

    if (lbRefract_GhostEnabled()) {
        HSD_TObj* tobj = lbl_804336D0.tobj_list[arg2];
        HSD_TObj* saved_next = tobj->next;
        GXColor tint = { 170, 220, 255, 96 };
        GXColor hi = { 245, 252, 255, 168 };

        /* Bind only the 32x32 IA8 lens map (GX_TEXMAP0); leave the uncopied EFB
         * copy texture (tobj->next) untouched so zero EFB split occurs. */
        /* HSD_MATRK-OK: put back right away */
        tobj->next = NULL;
        HSD_TObjSetup(tobj);
        tobj->next = saved_next;

        GXSetNumTexGens(1);
        GXSetTexCoordGen2(GX_TEXCOORD0, GX_TG_MTX3x4, GX_TG_NRM, GX_TEXMTX0,
                          GX_TRUE, GX_PTTEXMTX0);
        GXLoadTexMtxImm(texture_mtx, GX_PTTEXMTX0, GX_MTX3x4);

        GXSetNumChans(0);
        HSD_StateForgetNumChans();
        GXSetNumIndStages(0);
        GXSetTevDirect(GX_TEVSTAGE0);
        GXSetNumTevStages(1);
        GXSetTevColor(GX_TEVREG0, tint);
        GXSetTevColor(GX_TEVREG1, hi);
        GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
        GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_C0, GX_CC_C1, GX_CC_TEXC,
                        GX_CC_ZERO);
        GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_A0, GX_CA_A1, GX_CA_TEXA,
                        GX_CA_ZERO);
        GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                        GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                        GX_TRUE, GX_TEVPREV);

        compare = (rendermode & RENDER_ZMODE_ALWAYS) ? GX_ALWAYS : GX_LEQUAL;
        GXSetColorUpdate(GX_TRUE);
        GXSetAlphaUpdate(GX_FALSE);
        GXSetZMode(GX_TRUE, compare, GX_FALSE);
        GXSetZCompLoc(GX_TRUE);
        GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA,
                       GX_LO_CLEAR);
        GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
        GXSetDither(GX_FALSE);
        return;
    }
    HSD_TObjSetup(lbl_804336D0.tobj_list[arg2]);

    GXSetNumTexGens(2);
    GXSetTexCoordGen2(GX_TEXCOORD0, GX_TG_MTX3x4, GX_TG_NRM, GX_TEXMTX0,
                      GX_TRUE, GX_PTTEXMTX0);
    GXSetTexCoordGen2(GX_TEXCOORD1, GX_TG_MTX3x4, GX_TG_POS, 0, GX_FALSE,
                      GX_PTTEXMTX1);

    GXLoadTexMtxImm(texture_mtx, GX_PTTEXMTX0, GX_MTX3x4);
    GXLoadTexMtxImm(lbl_804336D0.texture_mtx, GX_PTTEXMTX1, GX_MTX3x4);

    GXSetNumChans(0);
    HSD_StateForgetNumChans();
    GXSetNumTevStages(1);
    write_z = GX_ITF_8;
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
    GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO,
                    GX_CC_TEXC);
    GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO,
                    GX_CA_TEXA);
    GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                    GX_FALSE, GX_TEVPREV);
    GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                    GX_FALSE, GX_TEVPREV);
    GXSetNumIndStages(1);
    GXSetIndTexOrder(GX_INDTEXSTAGE0, GX_TEXCOORD0, GX_TEXMAP0);
    GXSetIndTexCoordScale(GX_INDTEXSTAGE0, GX_ITS_1, GX_ITS_1);
    GXSetIndTexMtx(GX_ITM_0, texture_offset, s_copy_mip == 0 ? 2 : 1);

    GXSetTevIndirect(GX_TEVSTAGE0, GX_INDTEXSTAGE0, write_z, GX_ITB_ST,
                     GX_ITM_0, GX_ITW_OFF, GX_ITW_OFF, (GXBool) 0, (GXBool) 0,
                     GX_ITBA_OFF);

    GXSetColorUpdate(GX_TRUE);
    GXSetAlphaUpdate(GX_FALSE);

    write_z = (rendermode & RENDER_NO_ZUPDATE) ? 0 : 1;

    if (rendermode & RENDER_ZMODE_ALWAYS) {
        compare = GX_ALWAYS;
    } else {
        compare = GX_LEQUAL;
    }

    GXSetZMode(GX_TRUE, compare, write_z);
    GXSetZCompLoc(GX_TRUE);
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_SET);
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
    GXSetDither(GX_FALSE);
}

/// @brief Increment refraction effect user count.
void lbRefract_80022BB8(void)
{
    lbl_804336D0.refractionUserCount += 1;
}

/// @brief Decrement refraction effect user count.
void lbRefSetUnuse(void)
{
    lbl_804336D0.refractionUserCount -= 1;
    if (lbl_804336D0.refractionUserCount < 0) {
        HSD_ASSERTREPORT(0x31c, 0, "lbRefSetUnuse error!\n");
    }
}
