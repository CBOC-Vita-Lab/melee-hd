/* SPDX-License-Identifier: Unlicense */
/* nullgl: a GLES2 + EGL driver that does nothing, for the shader harvest (docs/SHADERPACK.md). LD_PRELOAD it into melee_host64_gx: the game, the GX SDK and the
 * whole vgx front and back end run as always (every shader text is made and dumped, GXV_SHADER_DUMP), but nothing is compiled, uploaded or drawn, so a harvest run
 * takes seconds where llvmpipe takes minutes. Pictures and read-backs are black: only for harvesting, never for picture tests.
 * Build: gcc -O2 -shared -fPIC -o nullgl.so tools/shaderpack/nullgl.c */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdint.h>
#include <string.h>

#define X __attribute__((visibility("default")))
static GLuint s_name = 1, s_prog, s_caps[8];
static GLint s_align = 4;

/* ---- EGL ---- */
X EGLDisplay eglGetPlatformDisplay(EGLenum p, void* d, const EGLAttrib* a) { (void) p; (void) d; (void) a; return (EGLDisplay) 1; }
X EGLDisplay eglGetDisplay(EGLNativeDisplayType d) { (void) d; return (EGLDisplay) 1; }
X EGLBoolean eglInitialize(EGLDisplay d, EGLint* a, EGLint* b) { (void) d; if (a) *a = 1; if (b) *b = 5; return EGL_TRUE; }
X EGLBoolean eglBindAPI(EGLenum a) { (void) a; return EGL_TRUE; }
X EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint* a, EGLConfig* c, EGLint s, EGLint* n) { (void) d; (void) a; (void) s; if (c) *c = (EGLConfig) 1; if (n) *n = 1; return EGL_TRUE; }
X EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext s, const EGLint* a) { (void) d; (void) c; (void) s; (void) a; return (EGLContext) 1; }
X EGLSurface eglCreatePbufferSurface(EGLDisplay d, EGLConfig c, const EGLint* a) { (void) d; (void) c; (void) a; return (EGLSurface) 1; }
X EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface a, EGLSurface b, EGLContext c) { (void) d; (void) a; (void) b; (void) c; return EGL_TRUE; }
X EGLint eglGetError(void) { return EGL_SUCCESS; }
X __eglMustCastToProperFunctionPointerType eglGetProcAddress(const char* n) { (void) n; return 0; }

/* ---- names ---- */
static void gen(GLsizei n, GLuint* o) { while (n-- > 0) *o++ = s_name++; }
X void glGenTextures(GLsizei n, GLuint* o) { gen(n, o); }
X void glGenBuffers(GLsizei n, GLuint* o) { gen(n, o); }
X void glGenFramebuffers(GLsizei n, GLuint* o) { gen(n, o); }
X void glGenRenderbuffers(GLsizei n, GLuint* o) { gen(n, o); }
X GLuint glCreateProgram(void) { return s_name++; }
X GLuint glCreateShader(GLenum t) { (void) t; return s_name++; }

/* ---- queries ---- */
X GLenum glGetError(void) { return GL_NO_ERROR; }
X const GLubyte* glGetString(GLenum e) {
    switch (e) {   /* what Mesa's llvmpipe says of the features the back end asks for */
    case GL_VERSION: return (const GLubyte*) "OpenGL ES 3.2 nullgl";
    case GL_RENDERER: return (const GLubyte*) "nullgl";
    case GL_EXTENSIONS: return (const GLubyte*) "GL_OES_depth24 GL_OES_depth_texture GL_OES_packed_depth_stencil GL_EXT_texture_compression_s3tc GL_EXT_texture_compression_dxt1 GL_OES_element_index_uint GL_OES_standard_derivatives GL_EXT_texture_filter_anisotropic";
    default: return (const GLubyte*) "nullgl";
    }
}
X void glGetIntegerv(GLenum e, GLint* v) {
    switch (e) {
    case GL_UNPACK_ALIGNMENT: *v = s_align; break;
    case 0x8D57: *v = 4; break;                    /* GL_MAX_SAMPLES (llvmpipe: 4) */
    case GL_MAX_TEXTURE_SIZE: *v = 16384; break;
    default: *v = 0;
    }
}
X void glGetProgramiv(GLuint p, GLenum e, GLint* v) { (void) p; *v = e == GL_LINK_STATUS || e == GL_VALIDATE_STATUS ? 1 : 0; }
X void glGetShaderiv(GLuint p, GLenum e, GLint* v) { (void) p; *v = e == GL_COMPILE_STATUS ? 1 : 0; }
X void glGetProgramInfoLog(GLuint p, GLsizei n, GLsizei* l, GLchar* s) { (void) p; if (l) *l = 0; if (n > 0 && s) *s = 0; }
X void glGetShaderInfoLog(GLuint p, GLsizei n, GLsizei* l, GLchar* s) { (void) p; if (l) *l = 0; if (n > 0 && s) *s = 0; }
X void glGetActiveUniform(GLuint p, GLuint i, GLsizei n, GLsizei* l, GLint* z, GLenum* t, GLchar* s) { (void) p; (void) i; if (l) *l = 0; if (z) *z = 1; if (t) *t = GL_FLOAT_VEC4; if (n > 0 && s) *s = 0; }
X GLint glGetUniformLocation(GLuint p, const GLchar* s) { uint32_t h = 2166136261u; (void) p; while (*s) h = (h ^ (unsigned char) *s++) * 16777619u; return (GLint) (h & 0x3FFF); }
static GLsizei s_samples;
X void glGetRenderbufferParameteriv(GLenum t, GLenum e, GLint* v) { (void) t; *v = e == 0x8CAB ? s_samples : 0; }
X GLenum glCheckFramebufferStatus(GLenum t) { (void) t; return GL_FRAMEBUFFER_COMPLETE; }
static int cap(GLenum e) { return e == 0x809E ? 1 : 0; }   /* GL_SAMPLE_ALPHA_TO_COVERAGE: the back end asks it back */
X void glEnable(GLenum e) { s_caps[cap(e)] = 1; }
X void glDisable(GLenum e) { s_caps[cap(e)] = 0; }
X GLboolean glIsEnabled(GLenum e) { return cap(e) ? (GLboolean) s_caps[1] : GL_FALSE; }
X void glPixelStorei(GLenum e, GLint v) { if (e == GL_UNPACK_ALIGNMENT) s_align = v; }
X void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void* p) { (void) x; (void) y; (void) t; if (p && w > 0 && h > 0) memset(p, 0, (size_t) w * (size_t) h * (f == GL_RGBA ? 4u : 1u)); }
X void glRenderbufferStorageMultisample(GLenum t, GLsizei s, GLenum f, GLsizei w, GLsizei h) { (void) t; (void) f; (void) w; (void) h; s_samples = s; }

/* ---- everything else: nothing ---- */
#define N0(f) X void f(void) {}
#define N1(f, A) X void f(A a) { (void) a; }
#define N2(f, A, B) X void f(A a, B b) { (void) a; (void) b; }
#define N3(f, A, B, C) X void f(A a, B b, C c) { (void) a; (void) b; (void) c; }
#define N4(f, A, B, C, D) X void f(A a, B b, C c, D d) { (void) a; (void) b; (void) c; (void) d; }
N1(glActiveTexture, GLenum) N2(glAttachShader, GLuint, GLuint) N3(glBindAttribLocation, GLuint, GLuint, const GLchar*) N2(glBindBuffer, GLenum, GLuint)
N2(glBindFramebuffer, GLenum, GLuint) N2(glBindRenderbuffer, GLenum, GLuint) N2(glBindTexture, GLenum, GLuint) N1(glBlendEquation, GLenum) N2(glBlendFunc, GLenum, GLenum)
N4(glBlendFuncSeparate, GLenum, GLenum, GLenum, GLenum) N4(glBufferData, GLenum, GLsizeiptr, const void*, GLenum) N4(glBufferSubData, GLenum, GLintptr, GLsizeiptr, const void*)
N1(glClear, GLbitfield) N4(glClearColor, GLfloat, GLfloat, GLfloat, GLfloat) N1(glClearDepthf, GLfloat) N1(glClearStencil, GLint)
N4(glColorMask, GLboolean, GLboolean, GLboolean, GLboolean) N1(glCompileShader, GLuint) N1(glCullFace, GLenum)
N2(glDeleteBuffers, GLsizei, const GLuint*) N2(glDeleteFramebuffers, GLsizei, const GLuint*) N1(glDeleteProgram, GLuint) N2(glDeleteRenderbuffers, GLsizei, const GLuint*)
N1(glDeleteShader, GLuint) N2(glDeleteTextures, GLsizei, const GLuint*) N1(glDepthFunc, GLenum) N1(glDepthMask, GLboolean) N2(glDepthRangef, GLfloat, GLfloat)
N1(glDisableVertexAttribArray, GLuint) N1(glEnableVertexAttribArray, GLuint) N3(glDrawArrays, GLenum, GLint, GLsizei) N4(glDrawElements, GLenum, GLsizei, GLenum, const void*)
N0(glFinish) N0(glFlush) N4(glFramebufferRenderbuffer, GLenum, GLenum, GLenum, GLuint) N1(glFrontFace, GLenum) N1(glGenerateMipmap, GLenum) N1(glLineWidth, GLfloat)
N1(glLinkProgram, GLuint) N4(glRenderbufferStorage, GLenum, GLenum, GLsizei, GLsizei) N4(glScissor, GLint, GLint, GLsizei, GLsizei)
N4(glShaderSource, GLuint, GLsizei, const GLchar* const*, const GLint*) N3(glStencilFunc, GLenum, GLint, GLuint) N1(glStencilMask, GLuint) N3(glStencilOp, GLenum, GLenum, GLenum)
N3(glTexParameteri, GLenum, GLenum, GLint) N3(glTexParameterf, GLenum, GLenum, GLfloat) N2(glUniform1i, GLint, GLint) N3(glUniform2f, GLint, GLfloat, GLfloat)
N3(glUniform4fv, GLint, GLsizei, const GLfloat*) N4(glUniformMatrix4fv, GLint, GLsizei, GLboolean, const GLfloat*) N1(glUseProgram, GLuint)
N4(glViewport, GLint, GLint, GLsizei, GLsizei)
X void glUniform4f(GLint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { (void) l; (void) a; (void) b; (void) c; (void) d; }
X void glVertexAttrib4f(GLuint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { (void) l; (void) a; (void) b; (void) c; (void) d; }
X void glVertexAttribPointer(GLuint i, GLint s, GLenum t, GLboolean n, GLsizei st, const void* p) { (void) i; (void) s; (void) t; (void) n; (void) st; (void) p; }
X void glFramebufferTexture2D(GLenum a, GLenum b, GLenum c, GLuint d, GLint e) { (void) a; (void) b; (void) c; (void) d; (void) e; }
X void glBlitFramebuffer(GLint a, GLint b, GLint c, GLint d, GLint e, GLint f, GLint g, GLint h, GLbitfield m, GLenum n) { (void) a; (void) b; (void) c; (void) d; (void) e; (void) f; (void) g; (void) h; (void) m; (void) n; }
X void glCompressedTexImage2D(GLenum a, GLint b, GLenum c, GLsizei d, GLsizei e, GLint f, GLsizei g, const void* p) { (void) a; (void) b; (void) c; (void) d; (void) e; (void) f; (void) g; (void) p; }
X void glCopyTexSubImage2D(GLenum a, GLint b, GLint c, GLint d, GLint e, GLint f, GLsizei g, GLsizei h) { (void) a; (void) b; (void) c; (void) d; (void) e; (void) f; (void) g; (void) h; }
X void glTexImage2D(GLenum a, GLint b, GLint c, GLsizei d, GLsizei e, GLint f, GLenum g, GLenum h, const void* p) { (void) a; (void) b; (void) c; (void) d; (void) e; (void) f; (void) g; (void) h; (void) p; }
X void glTexSubImage2D(GLenum a, GLint b, GLint c, GLint d, GLsizei e, GLsizei f, GLenum g, GLenum h, const void* p) { (void) a; (void) b; (void) c; (void) d; (void) e; (void) f; (void) g; (void) h; (void) p; }
