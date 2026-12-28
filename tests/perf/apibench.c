/*
 * apibench: the 68k time of the calls drawbench leaves out, one line each:
 * texture uploads in every format, reads, copies, mipmaps, buffers, the other
 * kinds of draw, flushes, state, objects, a link from the cache. From
 * ogles3's tests/perf (PI3_PLAN 11.3, step 0), what OpenGL ES 2.0 has of it.
 *   usage: apibench [MS=60] [TEST=part of a name]
 * Lines:  API <name> <ns a call> <ns a unit> <unit>
 * A call's time has what it waits for: read_*, *_finish wait for the GPU.
 * image_* gives the whole image and draws once with it (its GPU copy made).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <devices/timer.h>
#include <graphics/gfx.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/timer.h>
#include <proto/ogles2.h>
#include <GLES2/gl2ext.h>

/* ogles3's prepare tags, ours from PI3_PLAN 11.3's step 6 on; a library without them ignores them */
#ifndef OGLES2_CCT_PISTORM_PREPARE_TEXTURE
#define OGLES2_CCT_PISTORM_PREPARE_TEXTURE (OGLES2_CCT_PISTORM_MIN + 10)
#endif
#ifndef OGLES2_CCT_PISTORM_PREPARE_VERTEX_ARRAY
#define OGLES2_CCT_PISTORM_PREPARE_VERTEX_ARRAY (OGLES2_CCT_PISTORM_MIN + 11)
#endif

#define W 128
#define H 128
#define TS 256 /* the textures' side */
#define BIG 65536

struct GfxBase *GfxBase;
struct Device *TimerBase;
static struct timerequest tr;
static ULONG efreq;

static double now_us(void)
{
    struct EClockVal e;
    ReadEClock(&e);
    return ((double)e.ev_hi * 4294967296.0 + (double)e.ev_lo) * 1e6 / (double)efreq;
}

static const char *vs_src = "attribute vec4 a_pos; attribute vec4 a_col; attribute vec4 a_off; uniform mat4 u_m;\n"
                            "varying vec4 v_c; void main() { v_c = a_col; gl_Position = u_m * (a_pos + a_off); gl_PointSize = 2.0; }\n";
static const char *fs_src = "precision mediump float; varying vec4 v_c; uniform sampler2D u_t; uniform vec4 u_c;\n"
                            "void main() { gl_FragColor = v_c * u_c + texture2D(u_t, v_c.xy); }\n";
static const char *vs_skin = "attribute vec4 a_pos; attribute vec4 a_col; uniform vec4 u_b[96]; varying vec4 v_c;\n"
                             "void main() { int i = int(a_col.x * 95.0); v_c = u_b[i]; gl_Position = a_pos + u_b[i]; }\n";
static const char *fs_col = "precision mediump float; varying vec4 v_c; void main() { gl_FragColor = v_c; }\n";

static GLuint p_tex, p_skin, tex[8], fbo[2], fbotex[2], sb, db, si8, si16, si32, big, big2, upt;
static GLint u_m, u_c, u_b, u_t;
static UBYTE *src, *dst; /* 1 MB, 2 MB (640x480 RGBA is 1.2) */
static UBYTE *fsrc; /* 1 MB of floats from 0 to 16, as a picture's: src's bits are mostly floats below a half's
                     * normal ones, which the library converts apart, several times slower */
static UBYTE ci8[120];
static UWORD ci16[120];
static ULONG ci32[120]; /* a program's own indices */
static float m4[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

static GLuint link2(const char *vs, const char *fs)
{
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    GLint ok = 0;
    glShaderSource(v, 1, &vs, 0);
    glShaderSource(f, 1, &fs, 0);
    glCompileShader(v);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "a_pos");
    glBindAttribLocation(p, 1, "a_col");
    glBindAttribLocation(p, 2, "a_off");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

/* ---- textures */
static const struct { const char *name; GLenum ifmt, fmt, type; int bits, comp; } tf[] = {
    {"rgba8", GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE, 32, 0},
    {"rgb8", GL_RGB, GL_RGB, GL_UNSIGNED_BYTE, 24, 0},
    {"bgra8", GL_BGRA_EXT, GL_BGRA_EXT, GL_UNSIGNED_BYTE, 32, 0},
    {"luminance", GL_LUMINANCE, GL_LUMINANCE, GL_UNSIGNED_BYTE, 8, 0},
    {"alpha", GL_ALPHA, GL_ALPHA, GL_UNSIGNED_BYTE, 8, 0},
    {"lum_alpha", GL_LUMINANCE_ALPHA, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, 16, 0},
    {"rgb565", GL_RGB, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 16, 0},
    {"rgba4", GL_RGBA, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, 16, 0},
    {"rgb5_a1", GL_RGBA, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, 16, 0},
    {"rgba_half", GL_RGBA, GL_RGBA, GL_HALF_FLOAT_OES, 64, 0},
    {"rgb_half", GL_RGB, GL_RGB, GL_HALF_FLOAT_OES, 48, 0},
    {"lum_half", GL_LUMINANCE, GL_LUMINANCE, GL_HALF_FLOAT_OES, 16, 0},
    {"rgba_float", GL_RGBA, GL_RGBA, GL_FLOAT, 128, 0},
    {"rgb_float", GL_RGB, GL_RGB, GL_FLOAT, 96, 0},
    {"depth16", GL_DEPTH_COMPONENT, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, 16, 0},
    {"depth32", GL_DEPTH_COMPONENT, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, 32, 0},
    {"d24s8", GL_DEPTH_STENCIL_OES, GL_DEPTH_STENCIL_OES, GL_UNSIGNED_INT_24_8_OES, 32, 0},
    {"etc1", GL_ETC1_RGB8_OES, 0, 0, 4, 1},
    {"bc1", 0x83F0, 0, 0, 4, 1},
    {"bc3", 0x83F3, 0, 0, 8, 1}};
#define NTF (int)(sizeof(tf) / sizeof(tf[0]))
#define TEXELS(f) (tf[f].type == GL_FLOAT ? fsrc : src)

static void image(int f)
{
    if (tf[f].comp)
        glCompressedTexImage2D(GL_TEXTURE_2D, 0, tf[f].ifmt, TS, TS, 0, TS * TS * tf[f].bits / 8, src);
    else
        glTexImage2D(GL_TEXTURE_2D, 0, (GLint)tf[f].ifmt, TS, TS, 0, tf[f].fmt, tf[f].type, TEXELS(f));
}
static void arrays(GLuint buf, GLenum type);
static void t_image(int f, int n) /* the whole image and a draw with it: its GPU copy */
{
    glUseProgram(p_tex);
    arrays(sb, GL_FLOAT);
    while (n--) {
        image(f);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
}
static void sub(int f, int x, int y, int s)
{
    if (tf[f].comp)
        glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, x, y, s, s, tf[f].ifmt, s * s * tf[f].bits / 8, src);
    else
        glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, s, s, tf[f].fmt, tf[f].type, TEXELS(f));
}
static void t_sub(int f, int n) { while (n--) sub(f, 64, 64, 64); }
static void t_subodd(int f, int n) { while (n--) tf[f].comp ? sub(f, 4, 8, 60) : sub(f, 5, 7, 61); }
static void t_mip(int f, int n)
{
    while (n--) {
        sub(f, 0, 0, 4);
        glGenerateMipmap(GL_TEXTURE_2D);
    }
}

/* ---- draws; a: which */
static void arrays(GLuint buf, GLenum type)
{
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glVertexAttribPointer(0, 4, type, GL_FALSE, 32, (const void *)0);
    glVertexAttribPointer(1, 4, type, GL_FALSE, 32, (const void *)16);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
}
enum { D_ARRAYS, D_STRIP, D_FAN, D_LINES, D_LOOP, D_POINTS, D_U8, D_U16, D_U32, D_C8, D_C16, D_C32, D_DYN, D_DYNUP, D_STATICUP, D_NOCOL, D_VPORT, D_SCISSOR, D_CMASK, D_STENCIL, D_TPARAM, D_UNIF1, D_CULL, D_POLYOFF, D_FBTEX, D_VERT3000 };
static void t_draw(int a, int n)
{
    int i;
    glUseProgram(p_tex);
    arrays(a == D_DYN || a == D_DYNUP ? db : sb, GL_FLOAT);
    if (a == D_NOCOL)
        glDisableVertexAttribArray(1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, a == D_U8 ? si8 : a == D_U32 ? si32 : a >= D_C8 && a <= D_C32 ? 0 : si16);
    glBindBuffer(GL_ARRAY_BUFFER, a == D_DYNUP ? db : sb);
    if (a == D_STENCIL)
        glEnable(GL_STENCIL_TEST);
    if (a == D_SCISSOR)
        glEnable(GL_SCISSOR_TEST);
    for (i = 0; i < n; i++)
        switch (a) {
        case D_ARRAYS: glDrawArrays(GL_TRIANGLES, 0, 120); break;
        case D_VERT3000: glDrawArrays(GL_TRIANGLES, 0, 3000); break;
        case D_STRIP: glDrawArrays(GL_TRIANGLE_STRIP, 0, 40); break;
        case D_FAN: glDrawArrays(GL_TRIANGLE_FAN, 0, 40); break;
        case D_LINES: glDrawArrays(GL_LINES, 0, 40); break;
        case D_LOOP: glDrawArrays(GL_LINE_LOOP, 0, 40); break;
        case D_POINTS: glDrawArrays(GL_POINTS, 0, 40); break;
        case D_U8: glDrawElements(GL_TRIANGLES, 120, GL_UNSIGNED_BYTE, 0); break;
        case D_U32: glDrawElements(GL_TRIANGLES, 120, GL_UNSIGNED_INT, 0); break;
        case D_C8: glDrawElements(GL_TRIANGLES, 120, GL_UNSIGNED_BYTE, ci8); break;
        case D_C16: glDrawElements(GL_TRIANGLES, 120, GL_UNSIGNED_SHORT, ci16); break;
        case D_C32: glDrawElements(GL_TRIANGLES, 120, GL_UNSIGNED_INT, ci32); break;
        case D_DYNUP:
        case D_STATICUP: glBufferSubData(GL_ARRAY_BUFFER, (i & 7) * 32, 128, src); goto el;
        case D_VPORT: glViewport(i & 1, 0, W, H); goto el;
        case D_SCISSOR: glScissor(i & 1, 0, W, H); goto el;
        case D_CMASK: glColorMask(1, 1, 1, (GLboolean)(i & 1)); goto el;
        case D_STENCIL: glStencilFunc(GL_ALWAYS, i & 1, 255); goto el;
        case D_TPARAM: glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, i & 1 ? GL_REPEAT : GL_CLAMP_TO_EDGE); goto el;
        case D_UNIF1: glUniform4f(u_c, 1, 1, (float)i, 1); goto el;
        case D_CULL: i & 1 ? glEnable(GL_CULL_FACE) : glDisable(GL_CULL_FACE); goto el;
        case D_POLYOFF: glPolygonOffset((float)(i & 1), 0); goto el;
        case D_FBTEX: glBindTexture(GL_TEXTURE_2D, fbotex[i & 1]); goto el;
        default:
        el: glDrawElements(GL_TRIANGLES, 120, GL_UNSIGNED_SHORT, 0); break;
        }
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(1, 1, 1, 1);
    glViewport(0, 0, W, H);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
}
static void t_skin(int a, int n) /* a vec4s given, then a draw */
{
    glUseProgram(p_skin);
    arrays(sb, GL_FLOAT);
    while (n--) {
        glUniform4fv(u_b, a, (const GLfloat *)src);
        glDrawArrays(GL_TRIANGLES, 0, 120);
    }
}
/* A ring: each draw's vertices written behind the last one's, 64 KB, begun
 * again; a: 1 in a dynamic buffer, 2 in a static one */
static void t_ring(int a, int n)
{
    static ULONG at;
    GLuint b = a == 2 ? big2 : big;
    ULONG step = 40 * 32;
    glUseProgram(p_tex);
    arrays(sb, GL_FLOAT);
    glBindBuffer(GL_ARRAY_BUFFER, b);
    while (n--) {
        if (at + step > BIG)
            at = 0;
        glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)at, (GLsizeiptr)step, src);
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, (const void *)at);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, (const void *)(at + 16));
        glDrawArrays(GL_TRIANGLES, 0, 39);
        at += step;
    }
}

/* ---- the rest */
enum { X_CUBEFACE, X_COPYLUM };
static void t_x(int a, int n)
{
    static GLuint cube, lum;
    int i;
    if (!cube) {
        glGenTextures(1, &cube);
        glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
        for (i = 0; i < 6; i++)
            glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, src);
        glGenTextures(1, &lum);
        glBindTexture(GL_TEXTURE_2D, lum);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, W, H, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, src);
    }
    while (n--)
        switch (a) {
        case X_CUBEFACE:
            glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
            glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + n % 6, 0, 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, src);
            break;
        case X_COPYLUM:
            glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
            glBindTexture(GL_TEXTURE_2D, lum);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, W, H);
            break;
        }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
}

/* ---- jobs: a draw, then what ends or splits it */
enum { J_FLUSH, J_FINISH, J_SWAP, J_FBO, J_CLEARSWAP, J_CLEARFBO, J_READ1, J_READ128, J_COPYSUB, J_COPYIMG,
       J_DEPTHCLEAR, J_REREAD, J_FBOINVAL };
static void t_job(int a, int n)
{
    int i;
    glUseProgram(p_tex);
    arrays(sb, GL_FLOAT);
    glBindTexture(GL_TEXTURE_2D, a == J_COPYSUB || a == J_COPYIMG ? upt : tex[0]);
    if (a == J_READ1 || a >= J_READ128)
        glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
    for (i = 0; i < n; i++) {
        if (a == J_FBO || a == J_FBOINVAL || a == J_CLEARFBO)
            glBindFramebuffer(GL_FRAMEBUFFER, fbo[i & 1]);
        if (a == J_CLEARFBO || a == J_CLEARSWAP || a == J_FBOINVAL)
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (a != J_REREAD)
            glDrawArrays(GL_TRIANGLES, 0, 30);
        switch (a) {
        case J_FLUSH: glFlush(); break;
        case J_FINISH: glFinish(); break;
        case J_CLEARSWAP:
        case J_SWAP: aglSwapBuffers(); break;
        case J_READ1: glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, dst + 8192); break;
        case J_REREAD:
        case J_READ128: glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, dst + 8192); break;
        case J_COPYSUB: glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, W, H); break;
        case J_COPYIMG: glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, W, H, 0); break;
        case J_DEPTHCLEAR: glClear(GL_DEPTH_BUFFER_BIT); break;
        case J_FBOINVAL: {
            static const GLenum att = GL_DEPTH_ATTACHMENT;
            glDiscardFramebufferEXT(GL_FRAMEBUFFER, 1, &att);
        } break;
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
}

/* ---- buffers */
enum { B_DATA64K, B_DATA64KSTATIC, B_SUB64K, B_SUB64KSTATIC, B_MAP, B_SUB64, B_GENDEL, B_ORPHAN };
static void t_buf(int a, int n)
{
    void *p;
    GLuint b;
    glBindBuffer(GL_ARRAY_BUFFER, a == B_SUB64KSTATIC ? big2 : big);
    while (n--)
        switch (a) {
        case B_DATA64K: glBufferData(GL_ARRAY_BUFFER, BIG, src, GL_DYNAMIC_DRAW); break;
        case B_DATA64KSTATIC: glBufferData(GL_ARRAY_BUFFER, BIG, src, GL_STATIC_DRAW); break;
        case B_ORPHAN: glBufferData(GL_ARRAY_BUFFER, BIG, 0, GL_STREAM_DRAW); break;
        case B_SUB64K:
        case B_SUB64KSTATIC: glBufferSubData(GL_ARRAY_BUFFER, 0, BIG, src); break;
        case B_SUB64: glBufferSubData(GL_ARRAY_BUFFER, (n & 63) * 64, 64, src); break;
        case B_MAP:
            if ((p = glMapBufferOES(GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES)))
                *(volatile UBYTE *)p = 0;
            glUnmapBufferOES(GL_ARRAY_BUFFER);
            break;
        case B_GENDEL:
            glGenBuffers(1, &b);
            glBindBuffer(GL_ARRAY_BUFFER, b);
            glBufferData(GL_ARRAY_BUFFER, 1024, src, GL_STATIC_DRAW);
            glDeleteBuffers(1, &b);
            break;
        }
}

/* ---- calls that only set or answer */
enum { S_ERROR, S_GETINT, S_GETVP, S_GETFLOAT, S_ISENABLED, S_UNILOC, S_ATTRLOC, S_VIEWPORT, S_SCISSOR, S_BLENDFUNC, S_DEPTHMASK,
       S_COLORMASK, S_TEXPARAM, S_ACTIVETEX, S_CHECKFB, S_BINDFB, S_CLEARCOLOR, S_UNI1I, S_UNI4FV8, S_UNIM4X8, S_UNI4FV96, S_VAP_SAME,
       S_ENABLEVA, S_VATTR4F, S_GENDELTEX, S_SHADERCACHED, S_GETUNI, S_ISTEX };
static void t_set(int a, int n)
{
    GLint v[4];
    GLfloat fv[16];
    GLuint o;
    glUseProgram(a == S_UNI4FV96 || a == S_UNI4FV8 || a == S_UNIM4X8 ? p_skin : p_tex);
    for (; n; n--)
        switch (a) {
        case S_ERROR: glGetError(); break;
        case S_GETINT: glGetIntegerv(GL_CURRENT_PROGRAM, v); break;
        case S_GETVP: glGetIntegerv(GL_VIEWPORT, v); break;
        case S_GETFLOAT: glGetFloatv(GL_COLOR_CLEAR_VALUE, fv); break;
        case S_ISENABLED: glIsEnabled(GL_BLEND); break;
        case S_UNILOC: glGetUniformLocation(p_tex, "u_c"); break;
        case S_ATTRLOC: glGetAttribLocation(p_tex, "a_col"); break;
        case S_VIEWPORT: glViewport(n & 1, 0, W, H); break;
        case S_SCISSOR: glScissor(n & 1, 0, W, H); break;
        case S_BLENDFUNC: glBlendFunc(n & 1 ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); break;
        case S_DEPTHMASK: glDepthMask((GLboolean)(n & 1)); break;
        case S_COLORMASK: glColorMask(1, 1, 1, (GLboolean)(n & 1)); break;
        case S_TEXPARAM: glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, n & 1 ? GL_REPEAT : GL_CLAMP_TO_EDGE); break;
        case S_ACTIVETEX: glActiveTexture(GL_TEXTURE0 + (n & 1)); break;
        case S_CHECKFB: glCheckFramebufferStatus(GL_FRAMEBUFFER); break;
        case S_BINDFB: glBindFramebuffer(GL_FRAMEBUFFER, fbo[n & 1]); break;
        case S_CLEARCOLOR: glClearColor(0, 0, (float)(n & 1), 1); break;
        case S_UNI1I: glUniform1i(u_t, 0); break;
        case S_UNI4FV8: glUniform4fv(u_b, 8, (const GLfloat *)src); break;
        case S_UNI4FV96: glUniform4fv(u_b, 96, (const GLfloat *)src); break;
        case S_UNIM4X8: glUniform4fv(u_b, 32, (const GLfloat *)src); break;
        case S_VAP_SAME: glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, (const void *)16); break;
        case S_ENABLEVA: n & 1 ? glEnableVertexAttribArray(3) : glDisableVertexAttribArray(3); break;
        case S_VATTR4F: glVertexAttrib4f(5, 1, 1, 1, (float)n); break;
        case S_GENDELTEX:
            glGenTextures(1, &o);
            glBindTexture(GL_TEXTURE_2D, o);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, src);
            glDeleteTextures(1, &o);
            break;
        case S_SHADERCACHED: glDeleteProgram(link2(vs_src, fs_src)); break;
        case S_GETUNI: glGetUniformfv(p_tex, u_c, fv); break;
        case S_ISTEX: glIsTexture(tex[0]); break;
        }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glDepthMask(1);
    glColorMask(1, 1, 1, 1);
    glViewport(0, 0, W, H);
    glClearColor(0, 0, 0, 1);
}
/* ---- 640x480 framebuffer objects: what a game's post-processing does */
enum { P_DRAW, P_COPYSUB, P_READ, P_READBOX16, P_READODD, P_GENMIP };
#define PW 640
#define PH 480
static GLuint pf[1], pt[3];
static void big_setup(void)
{
    GLuint rb;
    int k;
    glGenFramebuffers(1, pf);
    glGenTextures(3, pt);
    for (k = 0; k < 3; k++) {
        glBindTexture(GL_TEXTURE_2D, pt[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, PW, PH, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, pf[0]);
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, PW, PH);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pt[0], 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        printf("the big framebuffer is incomplete\n");
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
}
static void t_big(int a, int n)
{
    glUseProgram(p_tex);
    arrays(sb, GL_FLOAT);
    while (n--) {
        glBindFramebuffer(GL_FRAMEBUFFER, pf[0]);
        glBindTexture(GL_TEXTURE_2D, tex[0]);
        glDrawArrays(GL_TRIANGLES, 0, 30);
        if (a == P_COPYSUB) {
            glBindTexture(GL_TEXTURE_2D, pt[2]);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, PW, PH);
        } else if (a == P_GENMIP) {
            glBindTexture(GL_TEXTURE_2D, pt[0]);
            glGenerateMipmap(GL_TEXTURE_2D);
        } else if (a == P_READ)
            glReadPixels(0, 0, PW, PH, GL_RGBA, GL_UNSIGNED_BYTE, dst);
        else if (a == P_READBOX16)
            glReadPixels(100, 100, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, dst);
        else if (a == P_READODD)
            glReadPixels(101, 99, 61, 61, GL_RGBA, GL_UNSIGNED_BYTE, dst);
        glFinish();
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
}
/* A 512x512 atlas (glyphs, lightmaps) and a small box of it changed: a bit 0:
 * between two draws that use it; bit 1: a job a time (the last one's box
 * changed while it may still run); bit 2: with mip levels; bit 3: 16-bit */
static void t_atlas(int a, int n)
{
    static GLuint at[32];
    GLenum ty = a & 8 ? GL_UNSIGNED_SHORT_5_6_5 : GL_UNSIGNED_BYTE, fm = a & 8 ? GL_RGB : GL_RGBA;
    int k, z = 512;
    if (!at[a]) {
        glGenTextures(1, &at[a]);
        glBindTexture(GL_TEXTURE_2D, at[a]);
        glTexImage2D(GL_TEXTURE_2D, 0, fm, z, z, 0, fm, ty, src);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, a & 4 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        if (a & 4)
            glGenerateMipmap(GL_TEXTURE_2D);
    }
    glUseProgram(p_tex);
    arrays(sb, GL_FLOAT);
    glBindTexture(GL_TEXTURE_2D, at[a]);
    if (a & 2)
        glBindFramebuffer(GL_FRAMEBUFFER, pf[0]);
    for (k = 0; k < n; k++) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, (k & 15) * 16, (k >> 4 & 15) * 16, 16, 16, fm, ty, src);
        if (a & 1)
            glDrawArrays(GL_TRIANGLES, 0, 30);
        if (a & 2)
            glFlush();
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
}
/* The cache cleaned and emptied whole, as each flush does: the call, and
 * what reading a KB of data again costs the program after it. */
static void t_cache(int a, int n)
{
    ULONG sum = 0, i;
    while (n--) {
        if (a & 1)
            CacheClearE(0, ~0UL, CACRF_ClearD);
        if (a >> 1)
            for (i = 0; i < ((ULONG)(a >> 1) << 10) / 4; i += 16)
                sum += ((volatile ULONG *)src)[i];
    }
    *(volatile ULONG *)dst = sum;
}
static void t_memmove(int a, int n)
{
    while (n--)
        memmove(dst, src, (size_t)a);
}
static void clear32(ULONG *d, ULONG n) /* n bytes, 32 a pass */
{
    __asm__ volatile("moveq #0,%%d1\n\tmoveq #0,%%d2\n\tmoveq #0,%%d3\n\tmoveq #0,%%d4\n\t"
                     "move.l %%d1,%%a1\n\tmove.l %%d1,%%a2\n\tmove.l %%d1,%%a3\n\tmove.l %%d1,%%d5\n"
                     "1:\tmovem.l %%d1-%%d5/%%a1-%%a3,(%0)\n\tlea (32,%0),%0\n\tsubq.l #1,%1\n\tbne.b 1b"
                     : "+a"(d), "+d"(n) : : "d1", "d2", "d3", "d4", "d5", "a1", "a2", "a3", "cc", "memory");
}
/* 1 MB allocated and freed: 0 not cleared, 1 cleared by exec, 2 by memset,
 * 3 by clear32; 4: copied over from another, 5: from an odd address */
static void t_alloc(int a, int n)
{
    while (n--) {
        ULONG *p = AllocVec(1048576, a == 1 ? MEMF_FAST | MEMF_CLEAR : MEMF_FAST);
        if (!p)
            return;
        if (a == 2)
            memset(p, 0, 1048576);
        else if (a == 3)
            clear32(p, 32768);
        else if (a == 4)
            memcpy(p, dst, 1048576);
        else if (a == 5)
            memcpy(p, dst + 1, 1048576);
        FreeVec(p);
    }
}
static void t_memcpy(int a, int n)
{
    while (n--)
        a ? (void)CopyMem(src, dst, BIG) : (void)memcpy(dst, src, BIG);
}

typedef void (*fn)(int a, int n);
static int ms = 60;
static const char *only;

static void run(const char *name, const char *more, fn f, int a, double units, const char *unit)
{
    char full[48];
    double t = 0, t0, start;
    long c = 0, n = 1;
    GLenum e;
    sprintf(full, "%s%s", name, more);
    if (only && !strstr(full, only))
        return;
    while (glGetError() != GL_NO_ERROR)
        ;
    f(a, 2); /* untimed: compiles, allocates */
    glFinish();
    e = glGetError();
    start = now_us();
    while (now_us() - start < ms * 1000.0) {
        t0 = now_us();
        f(a, (int)n);
        t0 = now_us() - t0;
        if (t0 < 1500 && n < 100) { /* longer rounds: the round's own set-up is in them */
            n = n < 10 ? 10 : 100;
            glFinish();
            continue;
        }
        t += t0;
        c += n;
        glFinish();
        aglSwapBuffers();
    }
    if (c)
        printf("API %-24s %10ld", full, (long)(t * 1000 / c));
    if (c && units > 0) {
        long x = (long)(t * 100000 / c / units);
        printf(" %8ld.%02ld %s", x / 100, x % 100, unit);
    }
    if (e != GL_NO_ERROR)
        printf("  GL error 0x%04lx", (unsigned long)e);
    printf("\n");
    fflush(stdout);
}

static void setup(void)
{
    int i, k;
    float *v = (float *)src;
    GLuint ds;
    for (i = 0; i < 262144; i++)
        ((ULONG *)src)[i] = (ULONG)i * 2654435761UL >> 1 & 0x3FFF3FFFUL; /* no NaN as a half float or a float */
    for (i = 0; i < 4096 * 8; i++)
        v[i] = (float)((i * 37) & 63) / 640.0f;
    glGenBuffers(1, &sb);
    glBindBuffer(GL_ARRAY_BUFFER, sb);
    glBufferData(GL_ARRAY_BUFFER, 3000 * 32, src, GL_STATIC_DRAW);
    glGenBuffers(1, &db);
    glBindBuffer(GL_ARRAY_BUFFER, db);
    glBufferData(GL_ARRAY_BUFFER, 40 * 32, src, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &big);
    glBindBuffer(GL_ARRAY_BUFFER, big);
    glBufferData(GL_ARRAY_BUFFER, BIG, src, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &big2);
    glBindBuffer(GL_ARRAY_BUFFER, big2);
    glBufferData(GL_ARRAY_BUFFER, BIG, src, GL_STATIC_DRAW);
    for (i = 0; i < 120; i++) {
        ci8[i] = (UBYTE)(i % 40);
        ci16[i] = (UWORD)(i % 40);
        ci32[i] = (ULONG)(i % 40);
    }
    glGenBuffers(1, &si8);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, si8);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, 120, ci8, GL_STATIC_DRAW);
    glGenBuffers(1, &si16);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, si16);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, 240, ci16, GL_STATIC_DRAW);
    glGenBuffers(1, &si32);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, si32);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, 480, ci32, GL_STATIC_DRAW);
    glGenTextures(8, tex);
    for (k = 0; k < 2; k++) {
        glBindTexture(GL_TEXTURE_2D, tex[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, src);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glGenTextures(2, fbotex);
    glGenFramebuffers(2, fbo);
    for (k = 0; k < 2; k++) {
        glBindTexture(GL_TEXTURE_2D, fbotex[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glGenRenderbuffers(1, &ds);
        glBindRenderbuffer(GL_RENDERBUFFER, ds);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, W, H);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo[k]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbotex[k], 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, ds);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glGenTextures(1, &upt);
    glUseProgram(p_tex);
    glUniformMatrix4fv(u_m, 1, GL_FALSE, m4);
    glUniform4f(u_c, 1, 1, 1, 1);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
}

int main(int argc, char **argv)
{
    struct BitMap *bm = 0;
    void *ctx = 0;
    ULONG err = 0;
    int i, rc = 20;
    for (i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "MS=", 3))
            ms = atoi(argv[i] + 3);
        else if (!strncmp(argv[i], "TEST=", 5))
            only = strcmp(argv[i] + 5, "all") ? argv[i] + 5 : 0;
    }
    if (OpenDevice((STRPTR)TIMERNAME, UNIT_ECLOCK, (struct IORequest *)&tr, 0))
        return 20;
    TimerBase = tr.tr_node.io_Device;
    {
        struct EClockVal e;
        efreq = ReadEClock(&e);
    }
    if ((GfxBase = (struct GfxBase *)OpenLibrary((STRPTR) "graphics.library", 39)))
        bm = AllocBitMap(W, H, 32, BMF_MINPLANES | BMF_SPECIALFMT | SHIFT_PIXFMT(PIXFMT_BGRA32), 0);
    src = AllocVec(1048576 + 64, MEMF_ANY | MEMF_CLEAR);
    dst = AllocVec(2097152 + 64, MEMF_ANY | MEMF_CLEAR);
    fsrc = AllocVec(1048576 + 64, MEMF_ANY);
    if (!bm || !src || !dst || !fsrc || !OGLES2Open()) {
        printf("needs a 32-bit bitmap, 4 MB and ogles2.library\n");
        goto out;
    }
    ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, OGLES2_CCT_DEPTH, 24, OGLES2_CCT_STENCIL, 8,
                                OGLES2_CCT_VSYNC, FALSE, TAG_DONE);
    if (!ctx) {
        printf("aglCreateContext2 failed (%lu)\n", (unsigned long)err);
        goto out;
    }
    for (i = 0; i < 262144; i++)
        ((float *)fsrc)[i] = (float)((ULONG)i * 2654435761UL >> 20) / 256.0f;
    aglMakeCurrent(ctx);
    p_tex = link2(vs_src, fs_src);
    p_skin = link2(vs_skin, fs_col);
    if (!p_tex || !p_skin) {
        printf("a program does not link (%u %u)\n", (unsigned)p_tex, (unsigned)p_skin);
        goto out;
    }
    u_m = glGetUniformLocation(p_tex, "u_m");
    u_c = glGetUniformLocation(p_tex, "u_c");
    u_b = glGetUniformLocation(p_skin, "u_b");
    u_t = glGetUniformLocation(p_tex, "u_t");
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    setup();
    printf("apibench %s, %d ms a test; %s", (const char *)glGetString(GL_VERSION), ms, (const char *)OGLES2Base->lib_IdString);
    run("memcpy_64K", "", t_memcpy, 0, BIG, "a byte");
    run("CopyMem_64K", "", t_memcpy, 1, BIG, "a byte");
    run("memmove_64K", "", t_memmove, BIG, BIG, "a byte");
    {
        static const char *const n[] = {"dirty", "exec_clear", "memset", "movem_clear", "copy", "copy_odd"};
        for (i = 0; i < 6; i++)
            run("alloc1M_", n[i], t_alloc, i, 1048576, "a byte");
    }
    run("cache_clean", "", t_cache, 1, 0, 0);
    run("walk_64K", "", t_cache, 64 << 1, 64, "a KB");
    run("walk_64K_after_clean", "", t_cache, 64 << 1 | 1, 64, "a KB");
    run("walk_512K", "", t_cache, 512 << 1, 512, "a KB");
    run("walk_512K_after_clean", "", t_cache, 512 << 1 | 1, 512, "a KB");
    for (i = 0; i < NTF; i++) {
        glBindTexture(GL_TEXTURE_2D, upt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        run("image_", tf[i].name, t_image, i, TS * TS, "a texel");
        image(i);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        if (tf[i].ifmt != GL_ETC1_RGB8_OES) { /* which takes no sub-images */
            run("sub64_", tf[i].name, t_sub, i, 64 * 64, "a texel");
            run("sub61_", tf[i].name, t_subodd, i, tf[i].comp ? 60 * 60 : 61 * 61, "a texel");
        }
        if (!tf[i].comp && tf[i].type != GL_FLOAT && tf[i].fmt != GL_DEPTH_COMPONENT && tf[i].fmt != GL_DEPTH_STENCIL_OES)
            run("mipmap_", tf[i].name, t_mip, i, TS * TS / 3, "a texel made");
        glDeleteTextures(1, &upt); /* the next format starts from nothing */
        glGenTextures(1, &upt);
    }
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    {
        static const char *const n[] = {"arrays", "strip", "fan", "lines", "line_loop", "points", "u8_static", "u16_static", "u32_static",
                                        "u8_client", "u16_client", "u32_client",
                                        "dynamic", "dynamic_sub128", "static_sub128", "one_array", "viewport", "scissor", "colormask", "stencil",
                                        "texparam", "uniform4f", "cull", "polyoffset", "fbo_textures", "3000_vertices"};
        for (i = 0; i <= D_VERT3000; i++)
            run("draw_", n[i], t_draw, i, 0, 0);
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    run("draw_skin_96vec4", "", t_skin, 96, 96 * 4, "a word");
    run("draw_skin_8vec4", "", t_skin, 8, 0, 0);
    run("ring64K_vertices", "", t_ring, 1, 0, 0);
    run("ring64K_static", "", t_ring, 2, 0, 0);
    big_setup();
    run("atlas512_box16", "", t_atlas, 0, 0, 0);
    run("atlas512_box16_draw", "", t_atlas, 1, 0, 0);
    run("atlas512_box16_job", "", t_atlas, 3, 0, 0);
    run("atlas512_mips_box16_draw", "", t_atlas, 5, 0, 0);
    run("atlas512_565_box16_draw", "", t_atlas, 9, 0, 0);
    {
        static const char *const n[] = {"cube_face", "copy_luminance"};
        for (i = 0; i <= X_COPYLUM; i++)
            run("x_", n[i], t_x, i, W * H, "a pixel");
    }
    {
        static const char *const n[] = {"draw", "copy_sub", "read", "read_16x16", "read_61x61", "gen_mipmap"};
        for (i = 0; i <= P_GENMIP; i++)
            run("640x480_", n[i], t_big, i, 0, 0);
    }
    glBindTexture(GL_TEXTURE_2D, upt);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    {
        static const char *const n[] = {"flush", "finish", "swap", "fbo_switch", "clear_swap", "clear_fbo", "read_1x1", "read_rgba", "copy_sub", "copy_image",
                                        "depth_clear", "reread_rgba", "fbo_discard"};
        for (i = 0; i <= J_FBOINVAL; i++)
            run("job_", n[i], t_job, i, i == J_REREAD ? W * H : 0, "a pixel");
    }
    {
        static const char *const n[] = {"data64K_dynamic", "data64K_static", "sub64K_dynamic", "sub64K_static", "map64K", "sub64", "gen_data1K_delete",
                                        "orphan64K"};
        for (i = 0; i <= B_ORPHAN; i++)
            run("buf_", n[i], t_buf, i, strstr(n[i], "64K") ? BIG : 0, "a byte");
    }
    {
        static const char *const n[] = {"glGetError", "glGetIntegerv", "get_viewport", "glGetFloatv", "glIsEnabled", "glGetUniformLocation",
                                        "glGetAttribLocation", "glViewport", "glScissor", "glBlendFunc", "glDepthMask", "glColorMask",
                                        "glTexParameteri", "glActiveTexture", "glCheckFramebuffer", "glBindFramebuffer", "glClearColor",
                                        "glUniform1i", "glUniform4fv_8", "glUniform4fv_32", "glUniform4fv_96", "glVertexAttribPointer",
                                        "glEnableVertexAttrib", "glVertexAttrib4f", "texture16_gen_del",
                                        "link_from_cache", "glGetUniformfv", "glIsTexture"};
        for (i = 0; i <= S_ISTEX; i++)
            run(n[i], "", t_set, i, 0, 0);
    }
    rc = 0;
    printf("DONE\n");
out:
    if (ctx) {
        aglMakeCurrent(0);
        aglDestroyContext(ctx);
    }
    OGLES2Close();
    if (dst)
        FreeVec(dst);
    if (fsrc)
        FreeVec(fsrc);
    if (src)
        FreeVec(src);
    if (bm)
        FreeBitMap(bm);
    if (GfxBase)
        CloseLibrary((struct Library *)GfxBase);
    CloseDevice((struct IORequest *)&tr);
    return rc;
}
