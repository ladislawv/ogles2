/*
 * M11 test: the extensions of docs/PI3_PLAN.md 11.3 step 7, taken over from
 * ogles3. On a hidden 128x128 bitmap; nothing to watch. Each part prints
 * what differs.
 *   usage: m11_ext [TEST=vao|unpack|map|multi|debug] [SEED=n]
 *   vao     OES_vertex_array_object: objects with buffers, layouts and
 *           element buffers of their own drawn in turn, what a bind changes
 *           and what not, buffers deleted while an object still uses them,
 *           objects deleted, errors, object 0 with the program's memory, no
 *           memory lost
 *   unpack  EXT_unpack_subimage: a box out of a larger picture in the
 *           program's memory, each format, rows as long as the box, the
 *           picture and in between, each alignment, given as an image and as
 *           a part of one, compared with the same box given by itself
 *   map     EXT_map_buffer_range: static and dynamic vertices and indices
 *           changed through mapped ranges between draws, some flushed piece
 *           by piece, every draw compared; errors; the ranges asked for
 *   multi   EXT_multi_draw_arrays: several ranges of arrays and of indices
 *           (each type, from a buffer and from memory) in one call; errors
 *   debug   KHR_debug: errors as messages to a callback and to the log,
 *           inserted messages, groups, filters, labels on every kind of
 *           object and gone with it, the limits, two contexts sharing, no
 *           memory lost
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <exec/memory.h>
#include <graphics/gfx.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/ogles2.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#define W 128
#define H 128

struct GfxBase *GfxBase;
static int failures, checks;
static ULONG seed = 1;
static GLubyte px[W * H * 4];

static ULONG rnd(ULONG n) /* 0 .. n - 1 */
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return (seed >> 4) % n;
}

static LONG ms(void)
{
    struct DateStamp d;
    DateStamp(&d);
    return d.ds_Minute * 60000L + d.ds_Tick * 20L;
}

static void check(int ok, const char *what)
{
    checks++;
    if (!ok)
        failures++;
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
}

/* The error is e, and only that one; FALSE prints it */
static int error_is(GLenum e, const char *what)
{
    GLenum got = glGetError();
    if (got == e && glGetError() == GL_NO_ERROR)
        return 1;
    printf("     %s: error 0x%lx, not 0x%lx\n", what, (unsigned long)got, (unsigned long)e);
    while (glGetError() != GL_NO_ERROR)
        ;
    return 0;
}

/* The extension is listed, and aglGetProcAddress knows its functions (up to a NULL) */
static int listed(const char *ext, const char *const *fn)
{
    const char *all = (const char *)glGetString(GL_EXTENSIONS), *at = all;
    ULONG n = strlen(ext);
    int ok = 0;
    while (at && (at = strstr(at, ext)) != 0) {
        if ((at == all || at[-1] == ' ') && (at[n] == ' ' || !at[n]))
            ok = 1;
        at += n;
    }
    if (!ok)
        printf("     %s is not listed\n", ext);
    for (; fn && *fn; fn++)
        if (!aglGetProcAddress(*fn)) {
            printf("     aglGetProcAddress(\"%s\") is NULL\n", *fn);
            ok = 0;
        }
    return ok;
}

/* Attributes 0 pos, 1 col */
static GLuint link2(const char *vs, const char *fs)
{
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    GLint ok = 0;
    char log[512];
    glShaderSource(v, 1, &vs, 0);
    glShaderSource(f, 1, &fs, 0);
    glCompileShader(v);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "pos");
    glBindAttribLocation(p, 1, "col");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (ok)
        return p;
    log[0] = 0;
    glGetProgramInfoLog(p, sizeof(log), 0, log);
    printf("link: %s\n", log);
    glDeleteProgram(p);
    return 0;
}

static const char *col_vs = "attribute vec4 pos; attribute vec4 col; varying vec4 v;\n"
                            "void main() { v = col; gl_Position = vec4(pos.xy, 0.0, 1.0); }\n";
static const char *col_fs = "precision mediump float; varying vec4 v; void main() { gl_FragColor = v; }\n";

/* ---- vao: an object a cell of 4x4, its rectangle in its own colour */
#define NVAO 8
#define CELL (W / 4)
struct vert
{
    GLfloat x, y;
    GLubyte c[4];
};

static void quad_of(int k, const GLubyte *c, struct vert *v)
{
    int i;
    for (i = 0; i < 4; i++) {
        v[i].x = (GLfloat)(k % 4 + (i & 1)) * 0.5f - 1.0f;
        v[i].y = (GLfloat)(k / 4 + (i >> 1)) * 0.5f - 1.0f;
        memcpy(v[i].c, c, 4);
    }
}

static int cells_are(GLubyte want[][4], int n, const char *what)
{
    int k;
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (k = 0; k < n; k++) {
        const GLubyte *g = px + ((k / 4 * CELL + CELL / 2) * W + k % 4 * CELL + CELL / 2) * 4;
        if (abs(g[0] - want[k][0]) > 1 || abs(g[1] - want[k][1]) > 1 || abs(g[2] - want[k][2]) > 1) {
            printf("     %s: cell %d is %d %d %d, not %d %d %d\n", what, k, g[0], g[1], g[2], want[k][0], want[k][1],
                   want[k][2]);
            return 0;
        }
    }
    return 1;
}

static void colour(GLubyte *c)
{
    c[0] = (GLubyte)(40 + rnd(200));
    c[1] = (GLubyte)(40 + rnd(200));
    c[2] = (GLubyte)(40 + rnd(200));
    c[3] = 255;
}

/* Object k's arrays: its vertices where its buffer has them, an element
 * buffer (16-bit indices, k odd 8-bit) whose triangles start `pad` indices in */
static void vao_fill(int k, GLuint vb, GLuint eb, const GLubyte *c)
{
    static const GLubyte tri[6] = {0, 1, 2, 2, 1, 3};
    struct vert v[12];
    GLushort s[32];
    GLubyte b[32];
    int i, pad = k * 3;
    memset(v, 0, sizeof(v));
    quad_of(k, c, v + k % 8);
    glBindBuffer(GL_ARRAY_BUFFER, vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, k % 3 ? GL_STATIC_DRAW : GL_DYNAMIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(struct vert), 0);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct vert), (const void *)8);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    for (i = 0; i < 32; i++)
        s[i] = b[i] = (GLubyte)(k % 8 + (i >= pad && i < pad + 6 ? tri[i - pad] : 0));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, eb);
    if (k & 1)
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, 32, b, GL_STATIC_DRAW);
    else
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, 64, s, GL_STATIC_DRAW);
}

static void vao_draw(int k)
{
    glDrawElements(GL_TRIANGLES, 6, k & 1 ? GL_UNSIGNED_BYTE : GL_UNSIGNED_SHORT,
                   (const void *)(ULONG)(k * 3 * (k & 1 ? 1 : 2)));
}

static void test_vao(struct BitMap *bm)
{
    static const char *const fn[] = {"glGenVertexArraysOES", "glDeleteVertexArraysOES", "glIsVertexArrayOES",
                                     "glBindVertexArrayOES", 0};
    GLubyte want[NVAO + 2][4], other[4] = {1, 2, 3, 255};
    struct vert mem[4];
    GLuint va[NVAO], vb[NVAO], eb[NVAO], p, again[NVAO], x;
    GLint i0, i1, i2, i3;
    ULONG before, after, err = 0;
    char msg[120];
    void *ctx, *pt;
    int k, r, ok;
    before = AvailMem(MEMF_ANY);
    ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, OGLES2_CCT_VSYNC, FALSE, TAG_DONE);
    if (!ctx) {
        check(0, "vao: a context of its own");
        return;
    }
    aglMakeCurrent(ctx);
    check(listed("GL_OES_vertex_array_object", fn), "vao: listed, its functions found");
    if (!(p = link2(col_vs, col_fs))) {
        check(0, "vao: links");
        goto out;
    }
    glUseProgram(p);
    glGenVertexArraysOES(NVAO, va);
    glGenBuffers(NVAO, vb);
    glGenBuffers(NVAO, eb);
    for (ok = 1, k = 0; k < NVAO; k++)
        ok = ok && va[k] && !glIsVertexArrayOES(va[k]);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING_OES, &i0);
    glBindVertexArrayOES(va[2]);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING_OES, &i1);
    ok = ok && !i0 && i1 == (GLint)va[2] && glIsVertexArrayOES(va[2]) && !glIsVertexArrayOES(0) &&
         !glIsVertexArrayOES(0x7FFFFFFF);
    glBindVertexArrayOES(0);
    check(ok && error_is(GL_NO_ERROR, "names"), "vao: names, an object once bound, the binding asked for");

    /* object 0: the program's memory, no element buffer */
    colour(want[NVAO]);
    quad_of(NVAO, want[NVAO], mem);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(struct vert), &mem[0].x);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct vert), mem[0].c);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    for (k = 0; k < NVAO; k++) {
        colour(want[k]);
        glBindVertexArrayOES(va[k]);
        vao_fill(k, vb[k], eb[k], want[k]);
    }
    for (ok = 1, r = 0; r < 3; r++) {
        glClear(GL_COLOR_BUFFER_BIT);
        for (k = 0; k < NVAO; k++) {
            int o = (k * 5 + r) % NVAO;
            glBindVertexArrayOES(va[o]);
            vao_draw(o);
            if (k == 3) {
                glBindVertexArrayOES(0);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }
        }
        ok = ok && cells_are(want, NVAO + 1, "in turn");
    }
    check(ok && error_is(GL_NO_ERROR, "drawn"), "vao: eight objects and object 0 drawn in turn");

    /* What a bind changes: the arrays and the element buffer; not the array buffer or the current values */
    glBindBuffer(GL_ARRAY_BUFFER, vb[1]);
    glBindVertexArrayOES(va[5]);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &i0);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &i1);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &i2);
    glGetVertexAttribiv(3, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &i3);
    ok = i0 == (GLint)eb[5] && i1 == (GLint)vb[1] && i2 == (GLint)vb[5] && !i3;
    glEnableVertexAttribArray(3); /* in va[5] only */
    glVertexAttrib4f(3, 1, 2, 3, 4);
    glBindVertexArrayOES(0);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &i0);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &i1);
    glGetVertexAttribiv(3, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &i2);
    glGetVertexAttribiv(3, GL_CURRENT_VERTEX_ATTRIB, &i3);
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pt);
    ok = ok && !i0 && !i1 && !i2 && i3 == 1 && pt == (void *)&mem[0].x;
    glBindVertexArrayOES(va[5]);
    glGetVertexAttribiv(3, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &i2);
    glDisableVertexAttribArray(3);
    check(ok && i2 && error_is(GL_NO_ERROR, "state"),
          "vao: a bind changes the arrays and the element buffer, nothing else");

    /* Errors: names never given, given and deleted, negative counts */
    glBindVertexArrayOES(0x1234);
    ok = error_is(GL_INVALID_OPERATION, "a name never given");
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING_OES, &i0);
    ok = ok && i0 == (GLint)va[5];
    glGenVertexArraysOES(-1, &x);
    ok = error_is(GL_INVALID_VALUE, "glGenVertexArraysOES(-1)") && ok;
    glDeleteVertexArraysOES(-1, &x);
    ok = error_is(GL_INVALID_VALUE, "glDeleteVertexArraysOES(-1)") && ok;
    glGenVertexArraysOES(1, &x);
    glBindVertexArrayOES(x);
    glDeleteVertexArraysOES(1, &x); /* the bound one: object 0 */
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING_OES, &i0);
    ok = ok && !i0 && !glIsVertexArrayOES(x);
    glBindVertexArrayOES(x);
    ok = error_is(GL_INVALID_OPERATION, "a deleted name") && ok;
    x = 0;
    glDeleteVertexArraysOES(1, &x);
    x = 0x5678;
    glDeleteVertexArraysOES(1, &x);
    check(ok && error_is(GL_NO_ERROR, "names that are none deleted"), "vao: errors, the bound object deleted");

    /* Buffers deleted while an object not bound uses them: they stay; new ones under the
     * same names, filled with something else, are others; the bound one's are gone */
    glBindVertexArrayOES(va[7]);
    glDeleteBuffers(NVAO, vb);
    glDeleteBuffers(NVAO - 1, eb);
    for (ok = 1, k = 0; k < NVAO; k++)
        ok = ok && !glIsBuffer(vb[k]);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &i0);
    ok = ok && !i0;
    glGenBuffers(NVAO, again);
    glBindVertexArrayOES(0);
    for (k = 0; k < NVAO; k++) {
        struct vert v[12];
        for (r = 0; r < 3; r++)
            quad_of(15 - k, other, v + 4 * r);
        glBindBuffer(GL_ARRAY_BUFFER, again[k]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
    }
    glClear(GL_COLOR_BUFFER_BIT);
    for (k = 0; k < NVAO - 1; k++) {
        glBindVertexArrayOES(va[k]);
        vao_draw(k);
    }
    memset(want[7], 0, 4);
    memset(want[8], 0, 4);
    ok = ok && cells_are(want, NVAO + 1, "deleted buffers");
    check(ok && error_is(GL_NO_ERROR, "deleted buffers"), "vao: deleted buffers stay while an object uses them");

    /* A mesh prepared with its object bound; one of the deleted buffers replaced in its object; a
     * clear by a drawn rectangle (a colour mask) with an object bound leaves its arrays */
    glBindVertexArrayOES(va[7]);
    colour(want[7]);
    vao_fill(7, again[7], eb[7], want[7]);
    aglSetParamsTags2(OGLES2_CCT_PISTORM_PREPARE_VERTEX_ARRAY, GL_UNSIGNED_BYTE, TAG_DONE);
    glBindVertexArrayOES(va[4]);
    colour(want[4]);
    vao_fill(4, again[4], again[5], want[4]);
    glBindVertexArrayOES(va[2]);
    glClear(GL_COLOR_BUFFER_BIT);
    vao_draw(2);
    glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_TRUE);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, W, H);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    for (k = 0; k < NVAO; k++) {
        glBindVertexArrayOES(va[k]);
        vao_draw(k);
    }
    ok = cells_are(want, NVAO, "refilled");
    check(ok && error_is(GL_NO_ERROR, "refilled"), "vao: prepared, given other buffers, cleared by a rectangle");

    /* Bound again and again: the time, and memory: buffers of 256 KB whose last user goes */
    {
        LONG t = ms(), t2, mid = 0;
        for (k = 0; k < 100000; k++)
            glBindVertexArrayOES(va[k & 7]);
        t2 = ms();
        for (k = 0; k < 44; k++) {
            GLuint a, b[2];
            if (k == 4) /* the context has what it keeps by now */
                mid = (LONG)AvailMem(MEMF_ANY);
            glGenVertexArraysOES(1, &a);
            glGenBuffers(2, b);
            glBindVertexArrayOES(a);
            glBindBuffer(GL_ARRAY_BUFFER, b[0]);
            glBufferData(GL_ARRAY_BUFFER, 256L << 10, 0, GL_STATIC_DRAW);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
            glEnableVertexAttribArray(0);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[1]);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, 256L << 10, 0, GL_STATIC_DRAW);
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0);
            glBindVertexArrayOES(0);
            glDeleteBuffers(2, b);
            if (k & 1) { /* the object goes, or its references do */
                glDeleteVertexArraysOES(1, &a);
            } else {
                glBindVertexArrayOES(a);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, mem);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
                glBindVertexArrayOES(0);
            }
            glFinish();
        }
        after = AvailMem(MEMF_ANY);
        sprintf(msg, "vao: buffers freed with their last object (%ld KB less now), 100,000 binds in %ld ms",
                (mid - (LONG)after) / 1024L, (long)(t2 - t));
        check(mid - (LONG)after < 1L << 20 && error_is(GL_NO_ERROR, "many"), msg);
    }
    glDeleteProgram(p);
out:
    aglDestroyContext(ctx);
    after = AvailMem(MEMF_ANY);
    sprintf(msg, "vao: the context's end returns the memory (%ld bytes less)", (long)before - (long)after);
    check((long)before - (long)after < 512L << 10, msg);
}

/* ---- unpack */
#define PW 53 /* the picture: 53 by 41 texels, up to 16 bytes each */
#define PH 41
#ifndef GL_HALF_FLOAT_OES
#define GL_HALF_FLOAT_OES 0x8D61
#endif
#ifndef GL_BGRA_EXT
#define GL_BGRA_EXT 0x80E1
#endif
static const char *tex_vs = "attribute vec4 pos; void main() { gl_Position = vec4(pos.xy, 0.0, 1.0); }\n";
static const char *tex_fs =
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n"
    "uniform sampler2D tex; uniform vec2 size;\n"
    "void main() { gl_FragColor = texture2D(tex, gl_FragCoord.xy / size); }\n";

static GLuint texture_new(void)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

/* The bound texture, w by h texels, a pixel each */
static void texture_read(GLuint p, int w, int h, GLubyte *to)
{
    static const GLfloat cover[6] = {-1, -1, 3, -1, -1, 3};
    glUniform2f(glGetUniformLocation(p, "size"), (GLfloat)w, (GLfloat)h);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, cover);
    glEnableVertexAttribArray(0);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, to);
}

static void unpack_state(int align, int row, int rows, int pixels)
{
    glPixelStorei(GL_UNPACK_ALIGNMENT, align);
    glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, row);
    glPixelStorei(GL_UNPACK_SKIP_ROWS_EXT, rows);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS_EXT, pixels);
}

static void test_unpack(void)
{
    static const struct {
        const char *name;
        GLenum format, type;
        int bpp;
    } f[] = {{"RGBA8", GL_RGBA, GL_UNSIGNED_BYTE, 4},
             {"BGRA8", GL_BGRA_EXT, GL_UNSIGNED_BYTE, 4},
             {"RGB8", GL_RGB, GL_UNSIGNED_BYTE, 3},
             {"LUMINANCE_ALPHA", GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, 2},
             {"LUMINANCE", GL_LUMINANCE, GL_UNSIGNED_BYTE, 1},
             {"ALPHA", GL_ALPHA, GL_UNSIGNED_BYTE, 1},
             {"565", GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 2},
             {"4444", GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, 2},
             {"5551", GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, 2},
             {"float RGBA", GL_RGBA, GL_FLOAT, 16},
             {"half-float RGB", GL_RGB, GL_HALF_FLOAT_OES, 6}};
    static const int al[4] = {1, 2, 4, 8};
    static GLubyte a[W * H * 4], b[W * H * 4];
    GLubyte *pic = malloc((PW * 16 + 8) * PH + 64), *box = malloc(PW * PH * 16);
    GLuint p = link2(tex_vs, tex_fs), t, u;
    GLint v[4], was;
    char msg[120];
    int k, n, i, y, ok;
    if (!p || !pic || !box) {
        check(0, "unpack: links, memory");
        goto out;
    }
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "tex"), 0);
    check(listed("GL_EXT_unpack_subimage", 0), "unpack: listed");
    ok = 1;
    glGetIntegerv(GL_UNPACK_ROW_LENGTH_EXT, &v[0]);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS_EXT, &v[1]);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS_EXT, &v[2]);
    ok = !v[0] && !v[1] && !v[2];
    unpack_state(8, 100, 7, 9);
    glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, -1);
    ok = error_is(GL_INVALID_VALUE, "a negative row length") && ok;
    glPixelStorei(GL_UNPACK_SKIP_ROWS_EXT, -1);
    ok = error_is(GL_INVALID_VALUE, "negative rows") && ok;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 3);
    ok = error_is(GL_INVALID_VALUE, "an alignment of 3") && ok;
    glPixelStorei(0x0CF0, 1); /* GL_UNPACK_SWAP_BYTES */
    ok = error_is(GL_INVALID_ENUM, "swapped bytes") && ok;
    glGetIntegerv(GL_UNPACK_ROW_LENGTH_EXT, &v[0]);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS_EXT, &v[1]);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS_EXT, &v[2]);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &v[3]);
    glGetIntegerv(GL_PACK_ALIGNMENT, &was);
    check(ok && v[0] == 100 && v[1] == 7 && v[2] == 9 && v[3] == 8 && was == 1 && error_is(GL_NO_ERROR, "state"),
          "unpack: the parameters kept, wrong ones refused");
    for (k = 0; k < (int)(sizeof(f) / sizeof(f[0])); k++) {
        int bpp = f[k].bpp;
        for (ok = 1, n = 0; n < 16 && ok; n++) {
            int w = 1 + (int)rnd(PW - 4), h = 1 + (int)rnd(PH - 4), sp = (int)rnd((ULONG)(PW - w)),
                sr = (int)rnd((ULONG)(PH - h)), row = n & 3 ? PW : n & 4 ? 0 : sp + w, align = al[rnd(4)];
            ULONG stride = ((ULONG)(row ? row : w) * bpp + align - 1) & ~(ULONG)(align - 1);
            if (!row) /* rows as long as the box */
                sp = 0;
            for (i = 0; i < (PW * 16 + 8) * PH; i++)
                pic[i] = (GLubyte)rnd(256);
            if (f[k].type == GL_FLOAT)
                for (i = 0; i < PH; i++)
                    for (y = 0; y < PW * 4; y++)
                        *(GLfloat *)(void *)(pic + (ULONG)i * stride + (ULONG)y * 4) = (GLfloat)rnd(256) / 255.0f;
            if (f[k].type == GL_HALF_FLOAT_OES) /* 0.5 up to 1 */
                for (i = 0; i + 1 < (PW * 16 + 8) * PH; i += 2)
                    pic[i] = (GLubyte)(0x38 + (pic[i] & 3));
            for (y = 0; y < h; y++)
                memcpy(box + (ULONG)y * w * bpp, pic + (ULONG)(sr + y) * stride + (ULONG)sp * bpp, (ULONG)w * bpp);
            t = texture_new(); /* the box by itself */
            unpack_state(1, 0, 0, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, f[k].format, w, h, 0, f[k].format, f[k].type, box);
            texture_read(p, w, h, a);
            u = texture_new();
            unpack_state(align, row, sr, sp);
            glTexImage2D(GL_TEXTURE_2D, 0, f[k].format, w, h, 0, f[k].format, f[k].type, pic);
            texture_read(p, w, h, b);
            ok = !memcmp(a, b, (ULONG)w * h * 4);
            if (!ok)
                printf("     %s, an image: %d by %d from %d, %d, rows of %d, alignment %d\n", f[k].name, w, h, sp, sr,
                       row, align);
            /* the same as a part of a larger level, whole and drawn before */
            for (i = 0; i < 2; i++) {
                GLuint q = i ? u : t;
                glBindTexture(GL_TEXTURE_2D, q);
                unpack_state(1, 0, 0, 0);
                memset(px, 0x40, sizeof(px));
                glTexImage2D(GL_TEXTURE_2D, 0, f[k].format, w + 3, h + 2, 0, f[k].format, f[k].type,
                             f[k].bpp > 4 ? 0 : (const void *)px);
                texture_read(p, w + 3, h + 2, i ? b : a);
                if (i)
                    unpack_state(align, row, sr, sp);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 2, 1, w, h, f[k].format, f[k].type, i ? pic : box);
                texture_read(p, w + 3, h + 2, i ? b : a);
            }
            if (memcmp(a, b, (ULONG)(w + 3) * (h + 2) * 4)) {
                printf("     %s, a part: %d by %d from %d, %d, rows of %d, alignment %d\n", f[k].name, w, h, sp, sr,
                       row, align);
                ok = 0;
            }
            glDeleteTextures(1, &t);
            glDeleteTextures(1, &u);
        }
        unpack_state(1, 0, 0, 0);
        sprintf(msg, "unpack: %s, 16 boxes as an image and as a part", f[k].name);
        check(ok && error_is(GL_NO_ERROR, f[k].name), msg);
    }

    /* glCopyTexImage2D, glCopyTexSubImage2D and glGenerateMipmap do not look at them */
    for (ok = 1, i = 0; i < 2; i++) {
        t = texture_new();
        for (y = 0; y < 16 * 16 * 4; y++)
            box[y] = (GLubyte)(y * 7 + i);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, box);
        texture_read(p, 16, 16, a);
        u = texture_new();
        unpack_state(8, 99, 5, 3);
        glCopyTexImage2D(GL_TEXTURE_2D, 0, i ? GL_LUMINANCE : GL_RGBA, 0, 0, 16, 16, 0);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 4, 4, 4, 4, 8, 8);
        glGenerateMipmap(GL_TEXTURE_2D);
        texture_read(p, 16, 16, b);
        for (y = 0; y < 16 * 16 * 4; y++) {
            int wantv = (y & 3) == 3 && i ? 255 : a[i ? y & ~3 : y];
            if (b[y] != wantv) {
                printf("     copied %s: byte %d is %d, not %d\n", i ? "LUMINANCE" : "RGBA", y, b[y], wantv);
                ok = 0;
                break;
            }
        }
        glGetIntegerv(GL_UNPACK_ROW_LENGTH_EXT, &v[0]);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS_EXT, &v[2]);
        ok = ok && v[0] == 99 && v[2] == 3;
        unpack_state(1, 0, 0, 0);
        glDeleteTextures(1, &t);
        glDeleteTextures(1, &u);
    }
    check(ok && error_is(GL_NO_ERROR, "copies"), "unpack: a copy from the framebuffer does not take them");
out:
    unpack_state(1, 0, 0, 0);
    glDisableVertexAttribArray(0);
    glDeleteProgram(p);
    free(pic);
    free(box);
}

/* ---- map: 16 rectangles of a mesh, a cell each, changed through mappings */
static void test_map(void)
{
    static const char *const fn[] = {"glMapBufferRangeEXT", "glFlushMappedBufferRangeEXT", 0};
    static const GLubyte tri[6] = {0, 1, 2, 2, 1, 3};
    static const GLubyte black[4] = {0, 0, 0, 0};
    const GLbitfield wr = GL_MAP_WRITE_BIT_EXT, fl = GL_MAP_FLUSH_EXPLICIT_BIT_EXT;
    GLubyte want[16][4], shown[16][4];
    struct vert v[16 * 4], *m;
    GLushort ix[16 * 6], *mi;
    GLuint p = link2(col_vs, col_fs), b[2];
    GLint i0;
    void *pt;
    char msg[120];
    int way, r, k, n, i, ok;
    if (!p) {
        check(0, "map: links");
        return;
    }
    glUseProgram(p);
    check(listed("GL_EXT_map_buffer_range", fn), "map: listed, its functions found");
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    for (way = 0; way < 4; way++) { /* static, dynamic; one job, or a flush between the changes */
        GLenum use = way & 1 ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW;
        glGenBuffers(2, b);
        for (k = 0; k < 16; k++) {
            colour(want[k]);
            quad_of(k, want[k], v + 4 * k);
            for (i = 0; i < 6; i++)
                ix[k * 6 + i] = (GLushort)(k * 4 + tri[i]);
        }
        glBindBuffer(GL_ARRAY_BUFFER, b[0]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, use);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(struct vert), 0);
        glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct vert), (const void *)8);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[1]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(ix), ix, use);
        for (ok = 1, r = 0; r < 24 && ok; r++) {
            glClear(GL_COLOR_BUFFER_BIT);
            glDrawElements(GL_TRIANGLES, 16 * 6, GL_UNSIGNED_SHORT, 0);
            if (way & 2)
                glFlush();
            memcpy(shown, want, sizeof(shown));
            k = (int)rnd(16);
            n = 1 + (int)rnd((ULONG)(16 - k));
            switch (r % 6) {
            case 0: /* a range written */
            case 1: /* the same, invalidated: all of it written */
                m = glMapBufferRangeEXT(GL_ARRAY_BUFFER, k * 4 * (GLintptr)sizeof(*v), n * 4 * (GLsizeiptr)sizeof(*v),
                                        wr | (r % 6 ? GL_MAP_INVALIDATE_RANGE_BIT_EXT : 0));
                for (i = 0; m && i < n; i++) {
                    colour(want[k + i]);
                    quad_of(k + i, want[k + i], m + 4 * i);
                }
                ok = m && glUnmapBufferOES(GL_ARRAY_BUFFER);
                break;
            case 2: /* two pieces of a range flushed */
                m = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 4 * (GLintptr)sizeof(*v), 15 * 4 * (GLsizeiptr)sizeof(*v),
                                        wr | fl | GL_MAP_UNSYNCHRONIZED_BIT_EXT);
                for (i = 0; m && i < 2; i++) {
                    int c = i ? 9 + (int)rnd(6) : (int)rnd(8);
                    colour(want[c + 1]);
                    quad_of(c + 1, want[c + 1], m + 4 * c);
                    glFlushMappedBufferRangeEXT(GL_ARRAY_BUFFER, c * 4 * (GLintptr)sizeof(*v), 4 * sizeof(*v));
                }
                ok = m && glUnmapBufferOES(GL_ARRAY_BUFFER);
                break;
            case 3: /* indices: a rectangle taken out, */
            case 4: /* and all of them back */
                n = r % 6 == 3 ? 1 : 16;
                if (n == 16)
                    k = 0;
                mi = glMapBufferRangeEXT(GL_ELEMENT_ARRAY_BUFFER, k * 12, n * 12, wr);
                for (i = 0; mi && i < n * 6; i++)
                    mi[i] = (GLushort)(n == 1 ? 0 : i / 6 * 4 + tri[i % 6]);
                ok = mi && glUnmapBufferOES(GL_ELEMENT_ARRAY_BUFFER);
                if (n == 1)
                    memcpy(want[k], black, 4);
                else
                    for (i = 0; i < 16; i++) { /* what the vertices still say */
                        m = glMapBufferRangeEXT(GL_ARRAY_BUFFER, i * 4 * (GLintptr)sizeof(*v), sizeof(*v),
                                                GL_MAP_READ_BIT_EXT);
                        ok = ok && m;
                        if (m)
                            memcpy(want[i], m->c, 4);
                        glUnmapBufferOES(GL_ARRAY_BUFFER);
                    }
                break;
            case 5: /* all of the buffer given up, written anew */
                m = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 0, sizeof(v), wr | GL_MAP_INVALIDATE_BUFFER_BIT_EXT);
                for (i = 0; m && i < 16; i++) {
                    colour(want[i]);
                    quad_of(i, want[i], m + 4 * i);
                }
                ok = m && glUnmapBufferOES(GL_ARRAY_BUFFER);
                break;
            }
            sprintf(msg, "round %d, drawn before the change", r);
            ok = ok && cells_are(shown, 16, msg);
            glClear(GL_COLOR_BUFFER_BIT);
            glDrawElements(GL_TRIANGLES, 16 * 6, GL_UNSIGNED_SHORT, 0);
            sprintf(msg, "round %d", r);
            ok = ok && cells_are(want, 16, msg);
        }
        glDeleteBuffers(2, b);
        sprintf(msg, "map: %s buffers changed 24 times%s", way & 1 ? "dynamic" : "static",
                way & 2 ? ", the job given to the GPU before" : "");
        check(ok && error_is(GL_NO_ERROR, "changes"), msg);
    }

    /* Errors, the pointer, and glMapBufferOES beside it */
    pt = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 0, 4, wr);
    ok = !pt && error_is(GL_INVALID_OPERATION, "no buffer");
    glGenBuffers(1, b);
    glBindBuffer(GL_ARRAY_BUFFER, b[0]);
    glBufferData(GL_ARRAY_BUFFER, 64, 0, GL_STATIC_DRAW);
    pt = glMapBufferRangeEXT(GL_TEXTURE_2D, 0, 4, wr);
    ok = !pt && error_is(GL_INVALID_ENUM, "a wrong target") && ok;
    pt = glMapBufferRangeEXT(GL_ARRAY_BUFFER, -4, 4, wr);
    ok = !pt && error_is(GL_INVALID_VALUE, "a negative offset") && ok;
    pt = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 48, 17, wr);
    ok = !pt && error_is(GL_INVALID_VALUE, "past the end") && ok;
    pt = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 0, 4, wr | 0x100);
    ok = !pt && error_is(GL_INVALID_VALUE, "an unknown bit") && ok;
    pt = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 0, 0, wr);
    ok = !pt && error_is(GL_INVALID_OPERATION, "no length") && ok;
    pt = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 0, 4, GL_MAP_UNSYNCHRONIZED_BIT_EXT);
    ok = !pt && error_is(GL_INVALID_OPERATION, "neither read nor written") && ok;
    pt = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 0, 4, GL_MAP_READ_BIT_EXT | GL_MAP_INVALIDATE_RANGE_BIT_EXT);
    ok = !pt && error_is(GL_INVALID_OPERATION, "read and invalidated") && ok;
    pt = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 0, 4, GL_MAP_READ_BIT_EXT | fl);
    ok = !pt && error_is(GL_INVALID_OPERATION, "flushed, not written") && ok;
    pt = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 16, 32, wr);
    ok = ok && pt;
    ok = !glMapBufferRangeEXT(GL_ARRAY_BUFFER, 0, 4, wr) && error_is(GL_INVALID_OPERATION, "mapped twice") && ok;
    ok = !glMapBufferOES(GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES) && error_is(GL_INVALID_OPERATION, "OES, mapped") && ok;
    glFlushMappedBufferRangeEXT(GL_ARRAY_BUFFER, 0, 4);
    ok = error_is(GL_INVALID_OPERATION, "flushed without the bit") && ok;
    {
        void *q = 0;
        glGetBufferPointervOES(GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER_OES, &q);
        glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_MAPPED_OES, &i0);
        ok = ok && q == pt && i0 && glUnmapBufferOES(GL_ARRAY_BUFFER);
        ok = !glUnmapBufferOES(GL_ARRAY_BUFFER) && error_is(GL_INVALID_OPERATION, "unmapped twice") && ok;
        q = glMapBufferOES(GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES);
        ok = ok && (GLubyte *)q + 16 == (GLubyte *)pt && glUnmapBufferOES(GL_ARRAY_BUFFER);
    }
    pt = glMapBufferRangeEXT(GL_ARRAY_BUFFER, 16, 32, wr | fl);
    glFlushMappedBufferRangeEXT(GL_ARRAY_BUFFER, 30, 3);
    ok = pt && error_is(GL_INVALID_VALUE, "flushed past its end") && ok;
    glFlushMappedBufferRangeEXT(GL_ARRAY_BUFFER, 32, 0);
    glUnmapBufferOES(GL_ARRAY_BUFFER);
    check(ok && error_is(GL_NO_ERROR, "the rest"), "map: errors, the pointer, OES_mapbuffer beside it");
    glDeleteBuffers(1, b);
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glDeleteProgram(p);
}

/* ---- multi: 16 rectangles, some of them drawn by one call */
static void test_multi(void)
{
    static const char *const fn[] = {"glMultiDrawArraysEXT", "glMultiDrawElementsEXT", 0};
    static const GLenum types[3] = {GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT, GL_UNSIGNED_INT};
    static const GLubyte tri[6] = {0, 1, 2, 2, 1, 3};
    static GLuint ix[16 * 6];
    GLubyte c[16][4], want[16][4];
    struct vert v[16 * 4];
    GLint first[16];
    GLsizei count[16];
    const void *at[16];
    GLuint p = link2(col_vs, col_fs), b[2];
    char msg[120];
    int k, n, t, way, ok, r;
    if (!p) {
        check(0, "multi: links");
        return;
    }
    glUseProgram(p);
    check(listed("GL_EXT_multi_draw_arrays", fn), "multi: listed, its functions found");
    for (k = 0; k < 16; k++) {
        colour(c[k]);
        quad_of(k, c[k], v + 4 * k);
    }
    glGenBuffers(2, b);
    glBindBuffer(GL_ARRAY_BUFFER, b[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(struct vert), 0);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct vert), (const void *)8);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    for (ok = 1, r = 0; r < 8 && ok; r++) {
        memset(want, 0, sizeof(want));
        for (n = 0, k = (int)rnd(3); k < 16; k += 1 + (int)rnd(3), n++) {
            first[n] = k * 4;
            count[n] = rnd(5) ? 4 : 0; /* some of them empty */
            if (count[n])
                memcpy(want[k], c[k], 4);
        }
        glClear(GL_COLOR_BUFFER_BIT);
        glMultiDrawArraysEXT(GL_TRIANGLE_STRIP, first, count, n);
        ok = cells_are(want, 16, "arrays");
    }
    check(ok && error_is(GL_NO_ERROR, "arrays"), "multi: glMultiDrawArraysEXT, some empty");
    for (t = 0; t < 3; t++)
        for (way = 0; way < 2; way++) { /* the indices in a buffer, in memory */
            int is = 1 << t;
            for (k = 0; k < 16 * 6; k++) {
                GLuint x = (GLuint)(k / 6 * 4 + tri[k % 6]);
                if (!t)
                    ((GLubyte *)ix)[k] = (GLubyte)x;
                else if (t == 1)
                    ((GLushort *)ix)[k] = (GLushort)x;
                else
                    ix[k] = x;
            }
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, way ? 0 : b[1]);
            if (!way)
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, 16 * 6 * is, ix, GL_STATIC_DRAW);
            for (ok = 1, r = 0; r < 8 && ok; r++) {
                memset(want, 0, sizeof(want));
                for (n = 0, k = (int)rnd(3); k < 16; k += 1 + (int)rnd(3), n++) {
                    at[n] = (way ? (const GLubyte *)ix : (const GLubyte *)0) + k * 6 * is;
                    count[n] = rnd(5) ? 6 : 0;
                    if (count[n])
                        memcpy(want[k], c[k], 4);
                }
                glClear(GL_COLOR_BUFFER_BIT);
                glMultiDrawElementsEXT(GL_TRIANGLES, count, types[t], at, n);
                ok = cells_are(want, 16, "elements");
            }
            sprintf(msg, "multi: glMultiDrawElementsEXT, %d-bit indices in %s", 8 * is, way ? "memory" : "a buffer");
            check(ok && error_is(GL_NO_ERROR, "elements"), msg);
        }
    glMultiDrawArraysEXT(GL_TRIANGLES, first, count, -1);
    ok = error_is(GL_INVALID_VALUE, "a negative count of draws");
    glMultiDrawElementsEXT(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, at, -1);
    ok = error_is(GL_INVALID_VALUE, "a negative count of indexed draws") && ok;
    count[0] = -1;
    glMultiDrawArraysEXT(GL_TRIANGLES, first, count, 1);
    ok = error_is(GL_INVALID_VALUE, "a negative count") && ok;
    count[0] = 3;
    glMultiDrawArraysEXT(0x20, first, count, 1);
    ok = error_is(GL_INVALID_ENUM, "a wrong mode") && ok;
    glMultiDrawArraysEXT(GL_TRIANGLES, first, count, 0);
    check(ok && error_is(GL_NO_ERROR, "no draws"), "multi: errors, no draws at all");
    glDeleteBuffers(2, b);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glDeleteProgram(p);
}

/* ---- debug */
static struct
{
    int calls;
    GLenum source, type, severity;
    GLuint id;
    GLsizei length;
    char text[256];
} cb;

static void GL_APIENTRY debug_cb(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length,
                                 const GLchar *message, const void *user)
{
    cb.calls += *(const int *)user;
    cb.source = source;
    cb.type = type;
    cb.id = id;
    cb.severity = severity;
    cb.length = length;
    strncpy(cb.text, message, sizeof(cb.text) - 1);
}

static GLint get_int(GLenum pname)
{
    GLint v = -999;
    glGetIntegerv(pname, &v);
    return v;
}

static int label_is(GLenum what, GLuint name, const char *label)
{
    char got[64] = "?";
    GLsizei l = -1;
    glGetObjectLabelKHR(what, name, sizeof(got), &l, got);
    if (!strcmp(got, label) && l == (GLsizei)strlen(label))
        return 1;
    printf("     object 0x%lx %lu: label \"%s\" (%ld), not \"%s\"\n", (unsigned long)what, (unsigned long)name, got,
           (long)l, label);
    return 0;
}

static void test_debug(struct BitMap *bm)
{
    static const char *const fn[] = {"glDebugMessageControlKHR", "glDebugMessageInsertKHR", "glDebugMessageCallbackKHR",
                                     "glGetDebugMessageLogKHR", "glPushDebugGroupKHR", "glPopDebugGroupKHR",
                                     "glObjectLabelKHR", "glGetObjectLabelKHR", "glObjectPtrLabelKHR",
                                     "glGetObjectPtrLabelKHR", "glGetPointervKHR", 0};
    static const char text[] = "a message of the program";
    static const int one = 1;
    static const GLenum kinds[7] = {GL_BUFFER_KHR, GL_SHADER_KHR,  GL_PROGRAM_KHR,     GL_TEXTURE,
                                    GL_RENDERBUFFER, GL_FRAMEBUFFER, GL_VERTEX_ARRAY_KHR};
    static char big[300];
    ULONG before, after, err = 0;
    GLenum src[2], type[2], sev[2];
    GLuint id[2], n, o[7], idf[2];
    GLsizei len[2], l;
    GLint i0;
    char log[160], label[16], msg[120], name[16];
    void *ctx, *two, *f = 0, *u = 0;
    int k, ok;
    before = AvailMem(MEMF_ANY);
    ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, OGLES2_CCT_VSYNC, FALSE, TAG_DONE);
    if (!ctx) {
        check(0, "debug: a context of its own");
        return;
    }
    aglMakeCurrent(ctx);
    check(listed("GL_KHR_debug", fn), "debug: listed, its functions found");
    check(!glIsEnabled(GL_DEBUG_OUTPUT_KHR) && !glIsEnabled(GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR) &&
              get_int(GL_DEBUG_GROUP_STACK_DEPTH_KHR) == 1 && get_int(GL_MAX_DEBUG_MESSAGE_LENGTH_KHR) == 256 &&
              get_int(GL_MAX_DEBUG_LOGGED_MESSAGES_KHR) == 64 && get_int(GL_MAX_DEBUG_GROUP_STACK_DEPTH_KHR) == 64 &&
              get_int(GL_MAX_LABEL_LENGTH_KHR) == 256 && get_int(GL_DEBUG_LOGGED_MESSAGES_KHR) == 0 &&
              error_is(GL_NO_ERROR, "limits"),
          "debug: output off, its limits");
    glEnable(0x1234);
    ok = error_is(GL_INVALID_ENUM, "off") && get_int(GL_DEBUG_LOGGED_MESSAGES_KHR) == 0;
    glEnable(GL_DEBUG_OUTPUT_KHR);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR);
    ok = ok && glIsEnabled(GL_DEBUG_OUTPUT_KHR) && glIsEnabled(GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR) &&
         get_int(GL_DEBUG_OUTPUT_KHR) == 1;
    glDebugMessageCallbackKHR(debug_cb, &one);
    glGetPointervKHR(GL_DEBUG_CALLBACK_FUNCTION_KHR, &f);
    glGetPointervKHR(GL_DEBUG_CALLBACK_USER_PARAM_KHR, &u);
    memset(&cb, 0, sizeof(cb));
    glEnable(0x1234);
    glBindTexture(0x4321, 0); /* the second error: a message too, glGetError has the first */
    check(ok && cb.calls == 2 && cb.source == GL_DEBUG_SOURCE_API_KHR && cb.type == GL_DEBUG_TYPE_ERROR_KHR &&
              cb.id == GL_INVALID_ENUM && cb.severity == GL_DEBUG_SEVERITY_HIGH_KHR && cb.text[0] &&
              cb.length == (GLsizei)strlen(cb.text) && f == (void *)debug_cb && u == (void *)&one &&
              error_is(GL_INVALID_ENUM, "the callback's error"),
          "debug: each error a message to the callback");
    glDebugMessageCallbackKHR(0, 0);
    glEnable(0x1234);
    ok = error_is(GL_INVALID_ENUM, "logged");
    glDebugMessageInsertKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, GL_DEBUG_TYPE_MARKER_KHR, 7,
                            GL_DEBUG_SEVERITY_NOTIFICATION_KHR, -1, text);
    n = (GLuint)get_int(GL_DEBUG_LOGGED_MESSAGES_KHR);
    l = get_int(GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH_KHR);
    check(ok && n == 2 && glGetDebugMessageLogKHR(2, sizeof(log), src, type, id, sev, len, log) == 2 &&
              src[0] == GL_DEBUG_SOURCE_API_KHR && type[0] == GL_DEBUG_TYPE_ERROR_KHR && l == len[0] &&
              src[1] == GL_DEBUG_SOURCE_APPLICATION_KHR && type[1] == GL_DEBUG_TYPE_MARKER_KHR && id[1] == 7 &&
              sev[1] == GL_DEBUG_SEVERITY_NOTIFICATION_KHR && len[1] == (GLsizei)sizeof(text) &&
              !strcmp(log + len[0], text) && get_int(GL_DEBUG_LOGGED_MESSAGES_KHR) == 0,
          "debug: without a callback the log, an inserted message");

    /* Groups and filters */
    glPushDebugGroupKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, 3, 5, "group, cut");
    glDebugMessageControlKHR(GL_DEBUG_SOURCE_API_KHR, GL_DEBUG_TYPE_ERROR_KHR, GL_DONT_CARE, 0, 0, GL_FALSE);
    glEnable(0x1234); /* filtered out in the group */
    ok = get_int(GL_DEBUG_GROUP_STACK_DEPTH_KHR) == 2 && get_int(GL_DEBUG_LOGGED_MESSAGES_KHR) == 1;
    glPopDebugGroupKHR();
    glEnable(0x1234); /* the filter went with the group */
    memset(log, 0, sizeof(log));
    ok = ok && glGetDebugMessageLogKHR(2, sizeof(log), 0, type, id, 0, 0, log) == 2 &&
         type[0] == GL_DEBUG_TYPE_PUSH_GROUP_KHR && type[1] == GL_DEBUG_TYPE_POP_GROUP_KHR && id[1] == 3 &&
         !strcmp(log, "group") && glGetDebugMessageLogKHR(5, 0, 0, type, 0, 0, 0, 0) == 1 &&
         type[0] == GL_DEBUG_TYPE_ERROR_KHR && error_is(GL_INVALID_ENUM, "in the group");
    idf[0] = 20;
    idf[1] = 22;
    glDebugMessageControlKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, GL_DEBUG_TYPE_OTHER_KHR, GL_DONT_CARE, 2, idf, GL_FALSE);
    for (k = 20; k < 24; k++) /* 21 and 23 come through; low severity never without asking */
        glDebugMessageInsertKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, GL_DEBUG_TYPE_OTHER_KHR, (GLuint)k,
                                k == 23 ? GL_DEBUG_SEVERITY_LOW_KHR : GL_DEBUG_SEVERITY_MEDIUM_KHR, -1, "x");
    ok = ok && glGetDebugMessageLogKHR(2, 0, 0, 0, id, 0, 0, 0) == 1 && id[0] == 21;
    glDebugMessageControlKHR(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, 0, GL_TRUE);
    for (k = 20; k < 24; k++)
        glDebugMessageInsertKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, GL_DEBUG_TYPE_OTHER_KHR, (GLuint)k,
                                GL_DEBUG_SEVERITY_LOW_KHR, -1, "x");
    ok = ok && glGetDebugMessageLogKHR(64, 0, 0, 0, 0, 0, 0, 0) == 4;
    check(ok && error_is(GL_NO_ERROR, "filters"), "debug: groups, filters by kind and by number");

    /* The limits: the log full, groups to the bottom and past it, texts too long */
    for (k = 0; k < 70; k++)
        glDebugMessageInsertKHR(GL_DEBUG_SOURCE_THIRD_PARTY_KHR, GL_DEBUG_TYPE_OTHER_KHR, (GLuint)k,
                                GL_DEBUG_SEVERITY_HIGH_KHR, 1, "yy");
    ok = get_int(GL_DEBUG_LOGGED_MESSAGES_KHR) == 64 && glGetDebugMessageLogKHR(1, 0, 0, 0, id, 0, 0, 0) == 1 &&
         id[0] == 0 && glGetDebugMessageLogKHR(100, 0, 0, 0, 0, 0, 0, 0) == 63;
    glDisable(GL_DEBUG_OUTPUT_KHR);
    for (k = 1; k < 64; k++)
        glPushDebugGroupKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, (GLuint)k, -1, "g");
    ok = ok && get_int(GL_DEBUG_GROUP_STACK_DEPTH_KHR) == 64 && error_is(GL_NO_ERROR, "63 groups");
    glPushDebugGroupKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, 64, -1, "g");
    ok = error_is(GL_STACK_OVERFLOW_KHR, "a group too many") && ok;
    for (k = 1; k < 64; k++)
        glPopDebugGroupKHR();
    ok = ok && error_is(GL_NO_ERROR, "popped");
    glPopDebugGroupKHR();
    ok = error_is(GL_STACK_UNDERFLOW_KHR, "no group left") && ok;
    memset(big, 'b', sizeof(big) - 1);
    glDebugMessageInsertKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, GL_DEBUG_TYPE_OTHER_KHR, 1, GL_DEBUG_SEVERITY_HIGH_KHR, 256,
                            big);
    ok = error_is(GL_INVALID_VALUE, "a message too long") && ok;
    glDebugMessageInsertKHR(GL_DEBUG_SOURCE_API_KHR, GL_DEBUG_TYPE_OTHER_KHR, 1, GL_DEBUG_SEVERITY_HIGH_KHR, -1, "x");
    ok = error_is(GL_INVALID_ENUM, "the library's own source") && ok;
    glDebugMessageControlKHR(GL_DONT_CARE, GL_DEBUG_TYPE_OTHER_KHR, GL_DONT_CARE, 2, idf, GL_FALSE);
    ok = error_is(GL_INVALID_OPERATION, "numbers of any source") && ok;
    glDebugMessageControlKHR(GL_DONT_CARE, GL_DONT_CARE, 0x77, 0, 0, GL_FALSE);
    ok = error_is(GL_INVALID_ENUM, "no severity") && ok;
    check(ok, "debug: the log full, 64 groups, errors");

    /* Labels: a kind of object each */
    glGenBuffers(1, &o[0]);
    glBindBuffer(GL_ARRAY_BUFFER, o[0]);
    o[1] = glCreateShader(GL_VERTEX_SHADER);
    o[2] = glCreateProgram();
    glGenTextures(1, &o[3]);
    glBindTexture(GL_TEXTURE_2D, o[3]);
    glGenRenderbuffers(1, &o[4]);
    glBindRenderbuffer(GL_RENDERBUFFER, o[4]);
    glGenFramebuffers(1, &o[5]);
    glBindFramebuffer(GL_FRAMEBUFFER, o[5]);
    glGenVertexArraysOES(1, &o[6]);
    glBindVertexArrayOES(o[6]);
    for (ok = 1, k = 0; k < 7; k++) {
        ok = label_is(kinds[k], o[k], "") && ok;
        sprintf(name, "object %d", k);
        glObjectLabelKHR(kinds[k], o[k], -1, name);
    }
    for (k = 0; k < 7; k++) {
        sprintf(name, "object %d", k);
        ok = label_is(kinds[k], o[k], name) && ok;
    }
    glObjectLabelKHR(GL_BUFFER_KHR, o[0], 4, "vertices");
    glGetObjectLabelKHR(GL_BUFFER_KHR, o[0], 3, &l, label);
    ok = ok && label_is(GL_BUFFER_KHR, o[0], "vert") && l == 2 && !strcmp(label, "ve");
    glObjectLabelKHR(GL_TEXTURE, o[3], 0, 0); /* none again */
    ok = ok && label_is(GL_TEXTURE, o[3], "");
    check(ok && error_is(GL_NO_ERROR, "labels"), "debug: labels on the seven kinds of object, cut, taken off");
    two = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, OGLES2_CCT_VSYNC, FALSE, OGLES2_CCT_SHARE_WITH,
                                (ULONG)ctx, TAG_DONE);
    ok = two != 0;
    if (two) { /* shared objects' labels are the group's, the others the context's own */
        aglMakeCurrent(two);
        ok = label_is(GL_BUFFER_KHR, o[0], "vert") && label_is(GL_PROGRAM_KHR, o[2], "object 2");
        glGenVertexArraysOES(1, &n);
        glBindVertexArrayOES(n);
        ok = ok && n == o[6] && label_is(GL_VERTEX_ARRAY_KHR, n, "");
        glObjectLabelKHR(GL_VERTEX_ARRAY_KHR, n, -1, "two's");
        ok = ok && label_is(GL_VERTEX_ARRAY_KHR, n, "two's") && error_is(GL_NO_ERROR, "the second context");
        glObjectLabelKHR(GL_RENDERBUFFER, o[4], -1, "from two");
        aglDestroyContext(two);
        aglMakeCurrent(ctx);
        ok = ok && label_is(GL_VERTEX_ARRAY_KHR, o[6], "object 6") && label_is(GL_RENDERBUFFER, o[4], "from two");
    }
    check(ok && error_is(GL_NO_ERROR, "shared labels"), "debug: labels in two contexts that share");
    glDeleteBuffers(1, &o[0]);
    glDeleteShader(o[1]);
    glDeleteProgram(o[2]);
    glDeleteRenderbuffers(1, &o[4]);
    glDeleteFramebuffers(1, &o[5]);
    glDeleteVertexArraysOES(1, &o[6]);
    glObjectLabelKHR(GL_TEXTURE, o[3], -1, "kept to the end");
    ok = 1;
    for (k = 0; k < 7; k++)
        if (k != 3) {
            glObjectLabelKHR(kinds[k], o[k], -1, "x");
            ok = error_is(GL_INVALID_VALUE, "a deleted object") && ok;
        }
    glGenBuffers(1, &n);
    glBindBuffer(GL_ARRAY_BUFFER, n); /* the name again: a new object */
    ok = ok && n == o[0] && label_is(GL_BUFFER_KHR, n, "");
    glObjectLabelKHR(0x1234, 1, -1, "x");
    ok = error_is(GL_INVALID_ENUM, "no kind of object") && ok;
    glObjectLabelKHR(GL_BUFFER_KHR, n, -1, big);
    ok = error_is(GL_INVALID_VALUE, "a label too long") && ok;
    glObjectPtrLabelKHR(&i0, -1, "x");
    ok = error_is(GL_INVALID_VALUE, "no sync object") && ok;
    glGetPointervKHR(GL_VENDOR, &f);
    ok = error_is(GL_INVALID_ENUM, "no pointer") && ok;
    check(ok, "debug: labels gone with their objects, errors");
    glEnable(GL_DEBUG_OUTPUT_KHR); /* left for the context's end: a log, a group, a filter, labels */
    glPushDebugGroupKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, 1, -1, "open");
    glDebugMessageControlKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, GL_DEBUG_TYPE_OTHER_KHR, GL_DONT_CARE, 2, idf, GL_FALSE);
    aglDestroyContext(ctx);
    after = AvailMem(MEMF_ANY);
    sprintf(msg, "debug: the contexts' end returns the memory (%ld bytes less)", (long)before - (long)after);
    check((long)before - (long)after < 512L << 10, msg);
}

int main(int argc, char **argv)
{
    LONG t0 = ms();
    struct BitMap *bm = 0;
    void *ctx = 0;
    ULONG err = 0;
    const char *only = 0;
    int i, rc = 20;
    for (i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "TEST=", 5))
            only = argv[i] + 5;
        else if (!strncmp(argv[i], "SEED=", 5))
            seed = (ULONG)atol(argv[i] + 5) * 2654435UL + 1;
    }
    if (only && !strcmp(only, "all"))
        only = 0;
    if ((GfxBase = (struct GfxBase *)OpenLibrary((STRPTR) "graphics.library", 39)))
        bm = AllocBitMap(W, H, 32, BMF_MINPLANES | BMF_SPECIALFMT | SHIFT_PIXFMT(PIXFMT_BGRA32), 0);
    if (!bm || !OGLES2Open()) {
        printf("needs a 32-bit bitmap and %s\n", OGLES2NAME);
        goto out;
    }
    printf("m11_ext: %s", (const char *)OGLES2Base->lib_IdString);
    if (!only || !strcmp(only, "vao"))
        test_vao(bm);
    if (!only || !strcmp(only, "debug"))
        test_debug(bm);
    ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, OGLES2_CCT_VSYNC, FALSE, TAG_DONE);
    if (!ctx) {
        printf("aglCreateContext2 failed (%lu)\n", (unsigned long)err);
        goto out;
    }
    aglMakeCurrent(ctx);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (!only || !strcmp(only, "unpack"))
        test_unpack();
    if (!only || !strcmp(only, "map"))
        test_map();
    if (!only || !strcmp(only, "multi"))
        test_multi();
    printf("%d checks, %d failed (%ld ms)\n", checks, failures, (long)(ms() - t0));
    rc = failures ? 10 : 0;
out:
    if (ctx)
        aglDestroyContext(ctx);
    OGLES2Close();
    if (bm) {
        WaitBlit();
        FreeBitMap(bm);
    }
    if (GfxBase)
        CloseLibrary((struct Library *)GfxBase);
    return rc;
}
