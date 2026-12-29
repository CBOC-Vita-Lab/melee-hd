// Shim that lets vitaGL's GLSL -> Cg translator (glsl_utils.c, preprocessor/*, shaders/glsl_translator_hdr.h; vitaGL by Rinnegatamante, LGPL-3.0-or-later per its file headers,
// copied unchanged except for two include lines) build outside vitaGL: the few vitaGL types, constants and helpers it names.
// The GXM back end drives it in the semantic-binding GLOBAL mode with a fixed table (varying name -> TEXCOORD/COLOR slot), so a
// vertex and a fragment shader translate independently of each other and a compiled GXP depends on its own text only.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef int GLsizei;
typedef char GLchar;
typedef int GLint;
typedef unsigned int GLuint;
#define GL_TRUE 1
#define GL_FALSE 0
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#ifndef __cplusplus   /* (C++ users of this header get std::min / max; the translator itself is C) */
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) ((a) > (b) ? (a) : (b))
#endif
#endif
// semantic binding kinds / resolution modes (vitaGL.h)
typedef enum { VGL_TYPE_TEXCOORD = 0x7101, VGL_TYPE_COLOR, VGL_TYPE_CLIP, VGL_TYPE_FOG, VGL_TYPE_TEXCOORD_CENTROID, VGL_TYPE_COLOR_CENTROID, VGL_TYPE_FOG_CENTROID } vglSemanticType;
enum { VGL_MODE_SHADER_PAIR = 0x7201, VGL_MODE_GLOBAL, VGL_MODE_POSTPONED };
#define SKIP_ERROR_HANDLING 1
#define MAX_CG_TEXCOORD_ID 10
#define MAX_CG_COLOR_ID 2
typedef struct {
    char texcoord_names[MAX_CG_TEXCOORD_ID][64];
    char color_names[MAX_CG_COLOR_ID][64];
    GLboolean texcoord_used[MAX_CG_TEXCOORD_ID];
    GLboolean color_used[MAX_CG_COLOR_ID];
} binds_map;
typedef struct {
    GLenum type;       // GL_VERTEX_SHADER / GL_FRAGMENT_SHADER
    char *source;      // malloc'ed GLSL in, malloc'ed Cg out (the translator frees and replaces it)
    uint32_t size;
    GLboolean is_glsl;
    binds_map semantics;
    void *prog;        // unused by the translator when nonzero-checks are bypassed (we call glsl_translator_process only)
} shader;
void *ml_shaderc_malloc(size_t n);
void ml_shaderc_free(void *p);
void *ml_shaderc_realloc(void *p, size_t n);
void ml_shaderc_log(const char *fmt, ...);
void ml_shaderc_add_semantic_binding(const GLchar *varying, GLint index, GLenum type);
#define vglMalloc ml_shaderc_malloc
#define vgl_free ml_shaderc_free
#define vgl_realloc ml_shaderc_realloc
#define vgl_log ml_shaderc_log
#define vglAddSemanticBinding ml_shaderc_add_semantic_binding
#define vgl_fast_memcpy memcpy
#define vgl_memset memset
#define sceClibMemcpy memcpy
#define sceClibMemmove memmove
#ifdef __cplusplus
}
#endif
