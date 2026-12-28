/*
 * M10 test: what a draw reads after a change (docs/PI3_PLAN.md 11.3). The
 * library keeps index ranges, converted arrays, indices and tiled textures
 * from draw to draw; this looks for one kept too long, and for a buffer
 * changed between draws of one frame that the draws before it must still see
 * as it was. On a hidden 128x128 bitmap; nothing to watch. Each part prints
 * what differs. The parts are ogles3's m8_draw (index ranges, in place,
 * reuse) and m8_updates (vbo, tex) as OpenGL ES 2.0.
 *   usage: m10_change [TEST=ranges|place|reuse|vbo|tex|mesh|prepare|refill] [SEED=n] [FRAMES=n]
 *   ranges  a mesh drawn again after a change of its indices: in place, in
 *           part, elsewhere in the buffer, between two draws of a frame,
 *           through a mapping, given again at the same size and another
 *   place   8-, 16- and 32-bit indices of one buffer; arrays from static and
 *           dynamic buffers and from the program's memory; a static buffer
 *           changed between frames and between draws
 *   reuse   the same draw twice, then one thing changed: a uniform, the
 *           texture, a parameter of it, its image, the array, the viewport
 *   vbo     three vertex and two index buffers, static and dynamic, changed
 *           at random (glBufferSubData, mappings, glBufferData, new ones)
 *           between draws whose colours come from them
 *   tex     textures of ten formats, with and without levels, changed at
 *           random (sub-images, images, clears by the GPU, glGenerateMipmap)
 *           between draws that show one texel each, and read back
 *   mesh    static buffers larger than the strips the library makes their GPU
 *           copies in (buffer.c, convert_copies), in layouts of every kind,
 *           drawn, changed across a strip's end and at the end, given anew:
 *           each vertex a pixel, each array's values its colours, all compared
 *   prepare textures and meshes prepared by OGLES2_CCT_PISTORM_PREPARE_TEXTURE
 *           and _PREPARE_VERTEX_ARRAY and changed around it: they draw as
 *           without; then the layouts of `mesh` again, each prepared
 *   refill  a static buffer given again before each of 600 draws of one
 *           frame: every draw right, and no memory lost (until 1.5 the Pi 4's
 *           library lost a block a draw from the 129th on)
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
#define CELL 8
#define CELLS (W / CELL * (H / CELL))

/* SGIS_texture_lod, EXT_texture_format_BGRA8888, OES_texture_half_float */
#ifndef GL_TEXTURE_MIN_LOD_SGIS
#define GL_TEXTURE_MIN_LOD_SGIS 0x813A
#define GL_TEXTURE_MAX_LOD_SGIS 0x813B
#define GL_TEXTURE_BASE_LEVEL_SGIS 0x813C
#define GL_TEXTURE_MAX_LEVEL_SGIS 0x813D
#endif
#ifndef GL_BGRA_EXT
#define GL_BGRA_EXT 0x80E1
#endif
#ifndef GL_HALF_FLOAT_OES
#define GL_HALF_FLOAT_OES 0x8D61
#endif

struct GfxBase *GfxBase;
static int failures, checks;
static ULONG seed = 1;
static GLubyte px[W * H * 4];
static struct { GLubyte c[4]; char what[90]; } want[CELLS];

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

/* Attributes 0 pos, 1 col, 2 ba */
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
    glBindAttribLocation(p, 2, "ba");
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

static int pixel_is(int x, int y, int r, int g, int b)
{
    GLubyte p[4] = {9, 9, 9, 9};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    if (abs(p[0] - r) < 2 && abs(p[1] - g) < 2 && abs(p[2] - b) < 2)
        return 1;
    printf("     pixel %d %d: %d %d %d, not %d %d %d\n", x, y, p[0], p[1], p[2], r, g, b);
    return 0;
}

/* The left half (r1 g1 b1) and the right (r2 g2 b2) */
static int halves(int r1, int g1, int b1, int r2, int g2, int b2)
{
    return pixel_is(8, H / 2, r1, g1, b1) & pixel_is(W - 8, H / 2, r2, g2, b2);
}

static const char *col_vs = "attribute vec4 pos; attribute vec4 col; varying vec4 v;\n"
                            "void main() { v = col; gl_Position = vec4(pos.xy, 0.0, 1.0); }\n";
static const char *col_fs = "precision mediump float; varying vec4 v; void main() { gl_FragColor = v; }\n";

/* ---- ranges: two meshes of six vertices, the red one (vertices 0 to 2) over
 * the left half and the green (3 to 5) over the right */
static const GLfloat two[12] = {-1, -3, -1, 3, -0.1f, 0, 1, -3, 1, 3, 0.1f, 0};
static const GLfloat twocol[24] = {1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1};

static int index_draw(ULONG off, int green)
{
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)off);
    return green ? halves(0, 0, 0, 0, 255, 0) : halves(255, 0, 0, 0, 0, 0);
}

static void test_ranges(void)
{
    static GLushort all[32768]; /* 64 KB */
    static const GLushort red[6] = {0, 1, 2, 0, 1, 2}, green[6] = {3, 4, 5, 3, 4, 5};
    static const ULONG at[2] = {2048, 8 * 1024 - 6};
    GLuint p = link2(col_vs, col_fs), bu[3];
    int k, ok[5] = {1, 1, 1, 1, 1};
    GLubyte *m;
    if (!p) {
        check(0, "ranges: links");
        return;
    }
    glUseProgram(p);
    glGenBuffers(3, bu);
    glBindBuffer(GL_ARRAY_BUFFER, bu[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(two), two, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, bu[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(twocol), twocol, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, 0);
    glEnableVertexAttribArray(1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, bu[2]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(all), all, GL_STATIC_DRAW);
    for (k = 0; k < 2; k++) {
        ULONG o = at[k];
        /* green first: a range kept too long then starts past the red's
         * vertices (the red's would do for the green) */
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)o, sizeof(green), green);
        ok[0] &= index_draw(o, 1);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)o, sizeof(red), red);
        ok[0] &= index_draw(o, 0) && index_draw(o, 0);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)o, sizeof(green), green);
        ok[0] &= index_draw(o, 1);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)o, 6, red);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)o + 6, 6, red);
        ok[0] &= index_draw(o, 0);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)o + 6, 6, green); /* half of them: both */
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)o);
        ok[0] &= halves(255, 0, 0, 0, 255, 0);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)o, sizeof(red), red);
        ok[1] &= index_draw(o, 0);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 32768, sizeof(green), green); /* elsewhere */
        ok[1] &= index_draw(o, 0) && index_draw(32768, 1) && index_draw(o, 0);
        /* both in one frame, a change between them */
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)o);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)o, sizeof(green), green);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)o);
        ok[2] &= halves(255, 0, 0, 0, 255, 0);
        if ((m = glMapBufferOES(GL_ELEMENT_ARRAY_BUFFER, GL_WRITE_ONLY_OES)) != 0)
            memcpy(m + o, red, sizeof(red));
        glUnmapBufferOES(GL_ELEMENT_ARRAY_BUFFER);
        ok[3] &= m && index_draw(o, 0);
        if ((m = glMapBufferOES(GL_ELEMENT_ARRAY_BUFFER, GL_WRITE_ONLY_OES)) != 0)
            memcpy(m + o, green, sizeof(green));
        glUnmapBufferOES(GL_ELEMENT_ARRAY_BUFFER);
        ok[3] &= m && index_draw(o, 1);
        memcpy((UBYTE *)all + o, red, sizeof(red)); /* all of it again, the same size */
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(all), all, GL_STATIC_DRAW);
        ok[4] &= index_draw(o, 0);
        memcpy((UBYTE *)all + o, green, sizeof(green)); /* and a smaller one */
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(all) / 2, all, GL_STATIC_DRAW);
        ok[4] &= index_draw(o, 1);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(all), all, GL_STATIC_DRAW);
    }
    check(ok[0], "ranges: glBufferSubData of a mesh's indices, whole and in part");
    check(ok[1], "ranges: glBufferSubData elsewhere in the buffer");
    check(ok[2], "ranges: a change between two draws of a frame");
    check(ok[3], "ranges: written through a mapping");
    check(ok[4] && glGetError() == GL_NO_ERROR, "ranges: glBufferData, the same size and another");
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDeleteBuffers(3, bu);
    glDeleteProgram(p);
}

/* ---- place: vertices 0 to 9 off screen, 10 to 12 a red triangle over the
 * left half, 13 to 15 a green one over the right: an index range that does
 * not start at 0. One element buffer holds 8-, 16- and 32-bit indices and
 * indices from 0 for a base vertex. */
enum { IP_U8 = 0, IP_U16 = 4, IP_U32 = 12, IP_ZERO = 24, IP_BYTES = 32 };

static void ip_draw(GLenum type, int off, int clear)
{
    if (clear)
        glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES, 3, type, (const void *)(ULONG)off);
}

static void test_place(void)
{
    static GLfloat pos[32], col[64], cl[64];
    static const GLubyte i8[3] = {10, 11, 12};
    static const GLushort i16[3] = {13, 14, 15}, zero[3] = {0, 1, 2}, left[3] = {10, 11, 12};
    static const GLuint i32[3] = {10, 11, 12};
    static const GLfloat blue[12] = {0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1};
    static const GLfloat yellow[12] = {1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1};
    GLubyte idx[IP_BYTES], *m;
    GLuint p = link2(col_vs, col_fs), bu[5];
    int k, ok;
    if (!p) {
        check(0, "place: links");
        return;
    }
    for (k = 0; k < 16; k++) {
        pos[2 * k] = pos[2 * k + 1] = 5.0f; /* off screen */
        col[4 * k + 3] = 1.0f;
        col[4 * k + (k < 13 ? 0 : 1)] = 1.0f; /* red to vertex 12, then green */
    }
    memcpy(pos + 20, two, sizeof(two));
    memset(idx, 0, sizeof(idx));
    memcpy(idx + IP_U8, i8, sizeof(i8));
    memcpy(idx + IP_U16, i16, sizeof(i16));
    memcpy(idx + IP_U32, i32, sizeof(i32));
    memcpy(idx + IP_ZERO, zero, sizeof(zero));
    glGenBuffers(5, bu);
    glBindBuffer(GL_ARRAY_BUFFER, bu[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, bu[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(col), col, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, 0);
    glEnableVertexAttribArray(1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, bu[2]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STATIC_DRAW);
    glUseProgram(p);

    ip_draw(GL_UNSIGNED_BYTE, IP_U8, 1);
    ok = halves(255, 0, 0, 0, 0, 0);
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 1);
    ok &= halves(0, 0, 0, 0, 255, 0);
    ip_draw(GL_UNSIGNED_INT, IP_U32, 1);
    ok &= halves(255, 0, 0, 0, 0, 0);
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 1);
    ok &= halves(0, 0, 0, 0, 255, 0);
    check(ok, "place: 8-, 16- and 32-bit indices of one buffer, a frame each");
    ip_draw(GL_UNSIGNED_BYTE, IP_U8, 1);
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 0);
    ip_draw(GL_UNSIGNED_INT, IP_U32, 0);
    check(halves(255, 0, 0, 0, 255, 0), "place: 8-, 16- and 32-bit indices of one buffer in one frame");
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElementsBaseVertexOES(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const void *)IP_ZERO, 13);
    ok = halves(0, 0, 0, 0, 255, 0);
    glDrawElementsBaseVertexOES(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const void *)IP_ZERO, 10);
    check(ok && halves(255, 0, 0, 0, 255, 0), "place: indices from 0 with base vertices 13 and 10");

    /* the colours from a dynamic buffer, then from the program's memory: blue */
    memcpy(cl, col, sizeof(cl));
    memcpy(cl + 52, blue, sizeof(blue));
    glBindBuffer(GL_ARRAY_BUFFER, bu[3]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(cl), cl, GL_DYNAMIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, 0);
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 1);
    check(halves(0, 0, 0, 0, 0, 255), "place: a dynamic buffer's colours");
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, cl);
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 1);
    check(halves(0, 0, 0, 0, 0, 255), "place: a client array's colours");
    memcpy(cl + 52, yellow, sizeof(yellow)); /* the program changes them between two draws */
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 1);
    memcpy(cl + 40, blue, sizeof(blue));
    ip_draw(GL_UNSIGNED_BYTE, IP_U8, 0);
    memset(cl, 0, sizeof(cl));
    check(halves(0, 0, 255, 255, 255, 0), "place: a client array changed between two draws and after them");
    glBindBuffer(GL_ARRAY_BUFFER, bu[1]);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, 0);

    /* The element buffer changed between two draws of a frame, then drawn in
     * the next frame, then written through a mapping. */
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 1);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, IP_U16, sizeof(left), left);
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 0);
    ip_draw(GL_UNSIGNED_BYTE, IP_U8, 0);
    ok = halves(255, 0, 0, 0, 255, 0);
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 1);
    check(ok && halves(255, 0, 0, 0, 0, 0),
          "place: the element buffer changed between two draws of a frame, then the next frame");
    if ((m = glMapBufferOES(GL_ELEMENT_ARRAY_BUFFER, GL_WRITE_ONLY_OES)) != 0)
        memcpy(m + IP_U16, i16, sizeof(i16));
    ok = m && glUnmapBufferOES(GL_ELEMENT_ARRAY_BUFFER) == GL_TRUE;
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 1);
    check(ok && halves(0, 0, 0, 0, 255, 0), "place: the element buffer written through a mapping");

    /* A static buffer's copy: changed between frames (in place), within one
     * (a new copy), then another buffer in its place. */
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 1);
    ok = halves(0, 0, 0, 0, 255, 0);
    glBufferSubData(GL_ARRAY_BUFFER, 13 * 16, sizeof(blue), blue);
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 1);
    check(ok && halves(0, 0, 0, 0, 0, 255), "place: static colours changed between two frames");
    ip_draw(GL_UNSIGNED_BYTE, IP_U8, 1);
    glBufferSubData(GL_ARRAY_BUFFER, 10 * 16, sizeof(yellow), yellow);
    ip_draw(GL_UNSIGNED_SHORT, IP_U16, 0);
    ok = halves(255, 0, 0, 0, 0, 255);
    ip_draw(GL_UNSIGNED_BYTE, IP_U8, 0);
    check(ok && halves(255, 255, 0, 0, 0, 255), "place: static colours changed between two draws of a frame");
    for (k = 0; k < 64; k++)
        cl[k] = 1.0f;
    glBindBuffer(GL_ARRAY_BUFFER, bu[4]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(cl), cl, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, 0);
    glDeleteBuffers(1, &bu[1]);
    ip_draw(GL_UNSIGNED_BYTE, IP_U8, 1);
    check(halves(255, 255, 255, 0, 0, 0) && glGetError() == GL_NO_ERROR,
          "place: another buffer in place of a deleted one");
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDeleteBuffers(1, &bu[0]);
    glDeleteBuffers(3, &bu[2]);
    glDeleteProgram(p);
}

/* ---- reuse: the same draw twice, then one thing changed and a third */
static const char *at_vs = "attribute vec4 pos; void main() { gl_Position = vec4(pos.xy, 0.0, 1.0); }\n";
static const char *at_fs = "precision mediump float; uniform sampler2D s; uniform float at;\n"
                           "void main() { gl_FragColor = texture2D(s, vec2(at, 0.5)); }\n";

static void twice(GLsizei n)
{
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, n);
    glDrawArrays(GL_TRIANGLES, 0, n);
}

static void columns(GLubyte *d, const GLubyte c[4][4]) /* 4x4 texels, a colour a column */
{
    int k;
    for (k = 0; k < 16; k++)
        memcpy(d + k * 4, c[k & 3], 4);
}

static void test_reuse(void)
{
    static const GLfloat quads[3][12] = {
        {-1, -1, 3, -1, -1, 3, -1, -1, 3, -1, -1, 3}, /* the whole picture (twice) */
        {-1, -1, 0, -1, -1, 1, 0, -1, 0, 1, -1, 1},   /* the left half */
        {0, -1, 1, -1, 0, 1, 1, -1, 1, 1, 0, 1},      /* the right half */
    };
    static const GLubyte rgbw[4][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}};
    static const GLubyte other[4][4] = {{32, 223, 0, 255}, {64, 191, 0, 255}, {96, 159, 0, 255}, {128, 127, 0, 255}};
    static GLubyte yellow[4 * 4 * 4], green[4 * 4 * 4];
    GLubyte img[64];
    GLuint p = link2(at_vs, at_fs), t[2], vb[3];
    GLint at;
    int k;
    if (!p) {
        check(0, "reuse: links");
        return;
    }
    for (k = 0; k < 16; k++) {
        yellow[k * 4] = 255;
        yellow[k * 4 + 1] = green[k * 4 + 1] = 255;
        yellow[k * 4 + 3] = green[k * 4 + 3] = 255;
    }
    glGenTextures(2, t);
    for (k = 0; k < 2; k++) {
        glBindTexture(GL_TEXTURE_2D, t[k]);
        columns(img, k ? other : rgbw);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glBindTexture(GL_TEXTURE_2D, t[0]);
    glGenBuffers(3, vb);
    for (k = 0; k < 3; k++) {
        glBindBuffer(GL_ARRAY_BUFFER, vb[k]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quads[k]), quads[k], GL_STATIC_DRAW);
    }
    at = glGetUniformLocation(p, "at");
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "s"), 0);
    glBindBuffer(GL_ARRAY_BUFFER, vb[0]);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glEnableVertexAttribArray(0);
    glUniform1f(at, 0.375f);

    twice(3);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    check(halves(0, 255, 0, 0, 255, 0), "reuse: the same draw three times (green)");
    twice(3);
    glUniform1f(at, 0.625f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    check(halves(0, 0, 255, 0, 0, 255), "reuse: a uniform changed after two draws (blue)");
    glUniform1f(at, 0.375f);
    twice(3);
    glBindTexture(GL_TEXTURE_2D, t[1]);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    check(halves(64, 191, 0, 64, 191, 0), "reuse: another texture bound after two draws");
    glBindTexture(GL_TEXTURE_2D, t[0]);
    glUniform1f(at, 1.375f); /* GL_REPEAT: the second column; clamped: the last, white */
    twice(3);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    k = halves(255, 255, 255, 255, 255, 255);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    check(k && halves(0, 255, 0, 0, 255, 0), "reuse: a texture parameter changed after two draws, and back");
    glUniform1f(at, 0.375f);
    twice(3);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 0, 1, 4, GL_RGBA, GL_UNSIGNED_BYTE, yellow);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    check(halves(255, 255, 0, 255, 255, 0), "reuse: the texture's image changed after two draws (yellow)");
    glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 0, 1, 4, GL_RGBA, GL_UNSIGNED_BYTE, green);
    twice(3);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST); /* one level: incomplete */
    glDrawArrays(GL_TRIANGLES, 0, 3);
    k = halves(0, 0, 0, 0, 0, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    check(k, "reuse: the texture made incomplete after two draws (black)");
    /* the arrays: the right half, then the left from another buffer */
    glBindBuffer(GL_ARRAY_BUFFER, vb[2]);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    twice(6);
    glBindBuffer(GL_ARRAY_BUFFER, vb[1]);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    check(halves(0, 255, 0, 0, 255, 0), "reuse: another array after two draws (both halves)");
    /* the viewport: the left half, then the right */
    glBindBuffer(GL_ARRAY_BUFFER, vb[0]);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glViewport(0, 0, W / 2, H);
    twice(3);
    glViewport(W / 2, 0, W / 2, H);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glViewport(0, 0, W, H);
    check(halves(0, 255, 0, 0, 255, 0) && glGetError() == GL_NO_ERROR,
          "reuse: another viewport after two draws (both halves)");
    glDisableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDeleteBuffers(3, vb);
    glDeleteTextures(2, t);
    glDeleteProgram(p);
}

/* ---- a frame of cells, one draw each */
static void cell(int i)
{
    glScissor(i % (W / CELL) * CELL, i / (W / CELL) * CELL, CELL, CELL);
}

/* The frame's cells against want[]; the first few that differ printed */
static int frame_right(int frame, int tol)
{
    int i, k, x, y, bad = 0;
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (i = 0; i < CELLS; i++) {
        int wrong = 0;
        const GLubyte *p = px;
        for (y = 0; y < CELL && !wrong; y++)
            for (x = 0; x < CELL && !wrong; x++) {
                p = px + ((i / (W / CELL) * CELL + y) * W + i % (W / CELL) * CELL + x) * 4;
                for (k = 0; k < 4; k++)
                    if (abs((int)p[k] - (int)want[i].c[k]) > tol)
                        wrong = 1;
            }
        if (wrong && bad++ < 3)
            printf("     frame %d cell %d (%s): %d %d %d %d, not %d %d %d %d\n", frame, i, want[i].what, p[0], p[1], p[2],
                   p[3], want[i].c[0], want[i].c[1], want[i].c[2], want[i].c[3]);
    }
    return bad;
}

static void maybe_flush(void)
{
    if (!rnd(100)) {
        if (rnd(2))
            glFlush();
        else
            glFinish();
    }
}

static GLubyte byte_of(GLfloat f)
{
    return (GLubyte)(int)(f * 255.0f + 0.25f); /* k / 255 */
}

/* ---- vbo: a buffer and what it must hold */
struct mirror
{
    GLuint b;
    GLenum usage;
    ULONG size;
    GLubyte *data;
};
static GLubyte tmp[65536];

/* A random change of `m`, bound to tg; unit: what a change must begin and
 * end at; fill makes its bytes. */
static const char *change(struct mirror *m, GLenum tg, ULONG unit, void (*fill)(GLubyte *, ULONG))
{
    static const GLenum us[3] = {GL_STATIC_DRAW, GL_DYNAMIC_DRAW, GL_STREAM_DRAW};
    ULONG n = m->size / unit, a, len;
    const char *s = "";
    GLubyte *p;
    a = rnd(n);
    len = rnd(4) ? 1 + rnd(8) : 1 + rnd(n);
    if (a + len > n)
        len = n - a;
    a *= unit;
    len *= unit;
    glBindBuffer(tg, m->b);
    switch (rnd(12)) {
    default:
        fill(tmp, len);
        glBufferSubData(tg, (GLintptr)a, (GLsizeiptr)len, tmp);
        memcpy(m->data + a, tmp, len);
        s = "sub";
        break;
    case 0: /* mapped, a part written */
    case 1:
        fill(tmp, len);
        if ((p = glMapBufferOES(tg, GL_WRITE_ONLY_OES)) != 0) {
            memcpy(p + a, tmp, len);
            memcpy(m->data + a, tmp, len);
        }
        glUnmapBufferOES(tg);
        s = "map";
        break;
    case 3:
        if (!rnd(6)) { /* all of it given again, perhaps with another usage */
            fill(m->data, m->size);
            if (!rnd(3))
                m->usage = us[rnd(3)];
            glBufferData(tg, (GLsizeiptr)m->size, m->data, m->usage);
            s = "data";
        }
        break;
    case 4:
        if (!rnd(12)) { /* another buffer in its place */
            glDeleteBuffers(1, &m->b);
            glGenBuffers(1, &m->b);
            glBindBuffer(tg, m->b);
            glBufferData(tg, (GLsizeiptr)m->size, m->data, m->usage);
            s = "new";
        }
        break;
    }
    return s;
}

static void make(struct mirror *m, GLenum tg, ULONG size, GLenum usage, void (*fill)(GLubyte *, ULONG))
{
    m->size = size;
    m->usage = usage;
    m->data = malloc(size);
    fill(m->data, size);
    glGenBuffers(1, &m->b);
    glBindBuffer(tg, m->b);
    glBufferData(tg, (GLsizeiptr)size, m->data, usage);
}

static void done(struct mirror *m)
{
    glDeleteBuffers(1, &m->b);
    free(m->data);
}

struct vert { GLfloat pos[2]; GLubyte rg[4]; GLfloat ba[2]; };
static const char *vbo_vs = "attribute vec4 pos; attribute vec4 col; attribute vec4 ba; varying vec4 v;\n"
                            "void main() { v = vec4(col.xy, ba.xy); gl_Position = vec4(pos.xy, 0.0, 1.0); }\n";

static void fill_verts(GLubyte *d, ULONG n) /* whole triangles that cover the picture, of one colour each */
{
    static const GLfloat cover[6] = {-1, -1, 3, -1, -1, 3};
    struct vert *v = (struct vert *)d;
    int k;
    for (n /= 3 * sizeof(*v); n; n--) {
        ULONG c = rnd(0x1000000);
        GLfloat b = (GLfloat)rnd(256) / 255.0f, a = (GLfloat)rnd(256) / 255.0f;
        for (k = 0; k < 3; k++, v++) {
            v->pos[0] = cover[2 * k];
            v->pos[1] = cover[2 * k + 1];
            v->rg[0] = (GLubyte)(c >> 16);
            v->rg[1] = (GLubyte)(c >> 8);
            v->rg[2] = v->rg[3] = (GLubyte)c;
            v->ba[0] = b;
            v->ba[1] = a;
        }
    }
}

static void fill_indices(GLubyte *d, ULONG n) /* a triangle of the first 60 each */
{
    GLushort *s = (GLushort *)d;
    for (n /= 6; n; n--, s += 3) {
        s[0] = (GLushort)(rnd(60) * 3);
        s[1] = (GLushort)(s[0] + 1);
        s[2] = (GLushort)(s[0] + 2);
    }
}

static void test_vbo(int frames)
{
    GLuint p = link2(vbo_vs, col_fs);
    struct mirror m[3], ix[2];
    int f, c, bad = 0, k;
    if (!p) {
        check(0, "vbo: links");
        return;
    }
    glUseProgram(p);
    make(&m[0], GL_ARRAY_BUFFER, 60 * 3 * sizeof(struct vert), GL_STATIC_DRAW, fill_verts);
    make(&m[1], GL_ARRAY_BUFFER, 700 * 3 * sizeof(struct vert), GL_STATIC_DRAW, fill_verts);
    make(&m[2], GL_ARRAY_BUFFER, 200 * 3 * sizeof(struct vert), GL_DYNAMIC_DRAW, fill_verts);
    make(&ix[0], GL_ELEMENT_ARRAY_BUFFER, 300 * 6, GL_STATIC_DRAW, fill_indices);
    make(&ix[1], GL_ELEMENT_ARRAY_BUFFER, 40 * 6, GL_DYNAMIC_DRAW, fill_indices);
    glEnable(GL_SCISSOR_TEST);
    for (k = 0; k < 3; k++)
        glEnableVertexAttribArray(k);
    for (f = 0; f < frames; f++) {
        /* some frames change nothing for a while (static again), some much */
        int busy = f % 12 < 3 ? 0 : f % 12 < 6 ? 8 : 2;
        glClear(GL_COLOR_BUFFER_BIT);
        for (c = 0; c < CELLS; c++) {
            const char *s = "none";
            const struct vert *v;
            int which = (int)rnd(3), i = (int)rnd(2);
            ULONG tri, first = 0, st = sizeof(struct vert);
            if (busy && !rnd(8 / busy))
                s = change(&m[rnd(3)], GL_ARRAY_BUFFER, 3 * sizeof(struct vert), fill_verts);
            if (busy && !rnd(16 / busy))
                s = change(&ix[i], GL_ELEMENT_ARRAY_BUFFER, 6, fill_indices);
            glBindBuffer(GL_ARRAY_BUFFER, m[which].b);
            if (rnd(2)) /* the arrays from a later triangle on */
                first = rnd(m[which].size / (3 * st) - 59);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, (GLsizei)st, (const void *)(first * 3 * st));
            glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, (GLsizei)st, (const void *)(first * 3 * st + 8));
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, (GLsizei)st, (const void *)(first * 3 * st + 12));
            cell(c);
            if (rnd(2)) {
                tri = rnd(m[which].size / (3 * st) - first);
                glDrawArrays(GL_TRIANGLES, (GLint)(tri * 3), 3);
                i = -1;
            } else {
                ULONG at = rnd(ix[i].size / 6);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ix[i].b);
                glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const void *)(at * 6));
                tri = ((const GLushort *)ix[i].data)[at * 3] / 3;
            }
            v = (const struct vert *)m[which].data + (first + tri) * 3;
            want[c].c[0] = v->rg[0];
            want[c].c[1] = v->rg[1];
            want[c].c[2] = byte_of(v->ba[0]);
            want[c].c[3] = byte_of(v->ba[1]);
            sprintf(want[c].what, "%s, buffer %d, indices %d, triangle %lu + %lu", s, which, i, (unsigned long)first, (unsigned long)tri);
            maybe_flush();
        }
        bad += frame_right(f, 1);
    }
    glDisable(GL_SCISSOR_TEST);
    {
        GLint u = 0;
        glBindBuffer(GL_ARRAY_BUFFER, m[1].b);
        glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_USAGE, &u);
        check((GLenum)u == m[1].usage, "vbo: GL_BUFFER_USAGE is what glBufferData gave");
    }
    check(!bad && glGetError() == GL_NO_ERROR, "vbo: every draw read its vertices and indices as they were at its place");
    for (k = 0; k < 3; k++) {
        glDisableVertexAttribArray(k);
        done(&m[k]);
    }
    done(&ix[0]);
    done(&ix[1]);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDeleteProgram(p);
}

/* ---- tex: sub-images, rendered and generated levels, read-backs */
static const struct tfmt { GLenum f, t; UBYTE bytes, n, bits[4], fb; const char *name; } tf[] = {
    {GL_RGBA, GL_UNSIGNED_BYTE, 4, 4, {8, 8, 8, 8}, 1, "RGBA"},
    {GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 2, 3, {5, 6, 5, 0}, 1, "RGB565"},
    {GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, 2, 4, {4, 4, 4, 4}, 1, "RGBA4"},
    {GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, 2, 4, {5, 5, 5, 1}, 1, "RGB5_A1"},
    {GL_RGB, GL_UNSIGNED_BYTE, 3, 3, {8, 8, 8, 0}, 1, "RGB"},
    {GL_LUMINANCE, GL_UNSIGNED_BYTE, 1, 1, {8, 0, 0, 0}, 0, "L"},
    {GL_ALPHA, GL_UNSIGNED_BYTE, 1, 1, {0, 0, 0, 8}, 0, "A"},
    {GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, 2, 2, {8, 0, 0, 8}, 0, "LA"},
    {GL_BGRA_EXT, GL_UNSIGNED_BYTE, 4, 4, {8, 8, 8, 8}, 1, "BGRA"},
    {GL_RGBA, GL_HALF_FLOAT_OES, 8, 4, {8, 8, 8, 8}, 0, "RGBA16F"},
};
#define NTF ((int)(sizeof(tf) / sizeof(tf[0])))
#define NTEX 6
#define TLEV 3
/* A texture and, for its first levels, the texels it must hold: 0 to 255 a
 * channel as RGBA8 shows them, known[] FALSE for levels glGenerateMipmap
 * made (their look is not checked) */
static struct mtex { GLuint t, fb; const struct tfmt *f; int w[TLEV], h[TLEV], known[TLEV], levels; GLubyte *px[TLEV]; } mt[NTEX];

static UWORD half_of(ULONG v) /* v / 256 of 0 to 255 as a half float: exact */
{
    int e = 0;
    if (!v)
        return 0;
    while (!(v & 128)) {
        v <<= 1;
        e++;
    }
    return (UWORD)(((14 - e) << 10) | ((v & 127) << 3));
}

/* A random texel of format f into the application's row, its RGBA8 look */
static GLubyte *texel(const struct tfmt *f, GLubyte *d, GLubyte *look)
{
    ULONG q[4], k;
    for (k = 0; k < 4; k++) {
        int b = f->bits[k];
        ULONG max = (1UL << b) - 1;
        q[k] = rnd(max + 1);
        look[k] = !b ? (k == 3 ? 255 : 0) : (GLubyte)(b == 8 ? q[k] : (q[k] * 510 + max) / (2 * max));
    }
    switch (f->t) {
    case GL_UNSIGNED_SHORT_5_6_5:   *(UWORD *)d = (UWORD)(q[0] << 11 | q[1] << 5 | q[2]); return d + 2;
    case GL_UNSIGNED_SHORT_4_4_4_4: *(UWORD *)d = (UWORD)(q[0] << 12 | q[1] << 8 | q[2] << 4 | q[3]); return d + 2;
    case GL_UNSIGNED_SHORT_5_5_5_1: *(UWORD *)d = (UWORD)(q[0] << 11 | q[1] << 6 | q[2] << 1 | q[3]); return d + 2;
    case GL_HALF_FLOAT_OES:
        for (k = 0; k < 4; k++) {
            ((UWORD *)d)[k] = half_of(q[k]);
            look[k] = (GLubyte)((q[k] * 510 + 256) / 512); /* v / 256 shown of 255 */
        }
        return d + 8;
    }
    if (f->f == GL_LUMINANCE || f->f == GL_LUMINANCE_ALPHA) {
        look[1] = look[2] = look[0];
        d[0] = (GLubyte)q[0];
        d[1] = f->n > 1 ? (GLubyte)q[3] : d[1];
    } else if (f->f == GL_ALPHA) {
        d[0] = (GLubyte)q[3];
    } else if (f->f == GL_BGRA_EXT) {
        d[0] = (GLubyte)q[2];
        d[1] = (GLubyte)q[1];
        d[2] = (GLubyte)q[0];
        d[3] = (GLubyte)q[3];
    } else {
        for (k = 0; k < f->n; k++)
            d[k] = (GLubyte)q[k];
    }
    return d + f->bytes;
}

/* A box of texels, its rows at a random alignment */
static int box_given(struct mtex *m, int l, int x, int y, int w, int h, int whole)
{
    int al = 1 << rnd(4), i, j;
    const struct tfmt *f = m->f;
    ULONG row = ((ULONG)w * f->bytes + al - 1) / al * al;
    if (row * h + 16 > sizeof(tmp))
        return 0;
    for (j = 0; j < h; j++) {
        GLubyte *d = tmp + (ULONG)j * row;
        for (i = 0; i < w; i++)
            d = texel(f, d, m->px[l] + ((ULONG)(y + j) * m->w[l] + x + i) * 4);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, al);
    if (whole)
        glTexImage2D(GL_TEXTURE_2D, l, (GLint)f->f, w, h, 0, f->f, f->t, tmp);
    else
        glTexSubImage2D(GL_TEXTURE_2D, l, x, y, w, h, f->f, f->t, tmp);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (!x && !y && w == m->w[l] && h == m->h[l])
        m->known[l] = 1;
    return 1;
}

/* The memory the library takes next holds garbage: the levels it does not
 * clear or write show it */
static void dirty_memory(void)
{
    APTR b[128];
    int i;
    for (i = 0; i < 128; i++)
        if ((b[i] = AllocMem(32768, MEMF_FAST | MEMF_REVERSE)))
            memset(b[i], 0xA5, 32768);
    for (i = 0; i < 128; i++)
        if (b[i])
            FreeMem(b[i], 32768);
}

static void tmake(struct mtex *m)
{
    int l, i;
    dirty_memory();
    memset(m, 0, sizeof(*m));
    m->f = &tf[rnd(NTF)];
    m->w[0] = rnd(4) ? 1 + (int)rnd(100) : 1 << rnd(7);
    m->h[0] = rnd(4) ? 1 + (int)rnd(100) : 1 << rnd(7);
    glGenTextures(1, &m->t);
    glGenFramebuffers(1, &m->fb);
    glBindTexture(GL_TEXTURE_2D, m->t);
    m->levels = rnd(2) ? 1 : TLEV;
    for (l = 1; l < m->levels; l++) {
        m->w[l] = m->w[l - 1] > 1 ? m->w[l - 1] / 2 : 1;
        m->h[l] = m->h[l - 1] > 1 ? m->h[l - 1] / 2 : 1;
    }
    while (m->levels > 1 && m->w[m->levels - 2] == 1 && m->h[m->levels - 2] == 1)
        m->levels--;
    for (l = 0; l < m->levels; l++) {
        m->px[l] = calloc((size_t)m->w[l] * m->h[l] * 4 + 4, 1);
        glTexImage2D(GL_TEXTURE_2D, l, (GLint)m->f->f, m->w[l], m->h[l], 0, m->f->f, m->f->t, 0);
        m->known[l] = 1;
        if (!rnd(4)) { /* left so: black, alpha 1 where the format has none */
            for (i = 0; i < m->w[l] * m->h[l] && !m->f->bits[3]; i++)
                m->px[l][i * 4 + 3] = 255;
            continue;
        }
        box_given(m, l, 0, 0, m->w[l], m->h[l] > 60 ? 60 : m->h[l], 0);
        if (m->h[l] > 60)
            box_given(m, l, 0, 60, m->w[l], m->h[l] - 60, 0);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL_SGIS, m->levels - 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

static void tdone(struct mtex *m)
{
    int l;
    glDeleteFramebuffers(1, &m->fb);
    glDeleteTextures(1, &m->t);
    for (l = 0; l < m->levels; l++)
        free(m->px[l]);
}

static int attach(struct mtex *m, int l)
{
    if (!m->f->fb)
        return 0;
    glBindFramebuffer(GL_FRAMEBUFFER, m->fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m->t, l);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

/* A box read back through a framebuffer against the model; the bytes between
 * its rows and past them must stay */
#define GUARD 256
static GLubyte back[104 * 104 * 4 + GUARD];
static int treads;
static int tread(struct mtex *m, int l, const char *when)
{
    int x = (int)rnd(m->w[l]), y = (int)rnd(m->h[l]), w = 1 + (int)rnd(m->w[l] - x), h = 1 + (int)rnd(m->h[l] - y), i, k, bad = 0;
    int al = 1 << rnd(4);
    ULONG row = ((ULONG)w * 4 + al - 1) / al * al, n = row * (ULONG)h + GUARD, u;
    if (!m->known[l] || !attach(m, l)) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return 0;
    }
    treads++;
    memset(back, 0xA5, n);
    glPixelStorei(GL_PACK_ALIGNMENT, al);
    glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, back);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (u = 0; u < n && !bad; u++)
        if ((u >= row * (ULONG)h || u % row >= (ULONG)w * 4) && back[u] != 0xA5) {
            printf("     read %s: byte %lu written, outside its %d of %lu a row, %d rows\n", when, (unsigned long)u, w * 4,
                   (unsigned long)row, h);
            bad = 1;
        }
    for (i = 0; i < w * h && !bad; i++) {
        const GLubyte *a = back + (ULONG)(i / w) * row + (i % w) * 4;
        const GLubyte *b = m->px[l] + ((ULONG)(y + i / w) * m->w[l] + x + i % w) * 4;
        for (k = 0; k < 4 && !bad; k++)
            if (abs((int)a[k] - (int)b[k]) > 1) {
                printf("     read %s: %s %dx%d level %d at %d %d: %d %d %d %d, not %d %d %d %d\n", when, m->f->name, m->w[0],
                       m->h[0], l, x + i % w, y + i / w, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
                bad = 1;
            }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return bad;
}

static const char *tchange(struct mtex *m)
{
    int l = (int)rnd(m->levels), w = m->w[l], h = m->h[l], x = (int)rnd(w), y = (int)rnd(h), i, j;
    int bw = rnd(4) ? 1 + (int)rnd(w - x < 20 ? w - x : 20) : 1 + (int)rnd(w - x);
    int bh = rnd(4) ? 1 + (int)rnd(h - y < 20 ? h - y : 20) : 1 + (int)rnd(h - y);
    glBindTexture(GL_TEXTURE_2D, m->t);
    switch (rnd(16)) {
    default:
        if (!rnd(6))
            x = y = 0, bw = w, bh = h;
        return box_given(m, l, x, y, bw, bh, 0) ? "sub-image" : "";
    case 0: /* a level given again */
        return box_given(m, l, 0, 0, w, h, 1) ? "image" : "";
    case 1:
        if (m->levels > 1 && m->f->t != GL_HALF_FLOAT_OES) {
            glGenerateMipmap(GL_TEXTURE_2D);
            for (i = 1; i < m->levels; i++)
                m->known[i] = 0;
            return "mipmap";
        }
        return "";
    case 2: /* cleared in a box: drawn by the GPU */
    case 3:
        if (attach(m, l)) {
            GLubyte c[4], on[4], *d;
            int part = !rnd(3), k; /* some channels only */
            for (i = 0; i < 4; i++) {
                c[i] = m->f->bits[i] ? (rnd(2) ? 255 : 0) : i == 3 ? 255 : 0;
                on[i] = !part || rnd(2);
            }
            glColorMask(on[0], on[1], on[2], on[3]);
            glScissor(x, y, bw, bh);
            glClearColor(c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, c[3] / 255.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glClearColor(0, 0, 0, 0);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            for (j = 0; j < bh; j++)
                for (i = 0; i < bw; i++)
                    for (d = m->px[l] + ((ULONG)(y + j) * w + x + i) * 4, k = 0; k < 4; k++)
                        if (on[k])
                            d[k] = c[k];
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return "clear";
    }
}

static const char *tex_fs = "precision mediump float; uniform sampler2D s; uniform vec2 at;\n"
                            "void main() { gl_FragColor = texture2D(s, at); }\n";

static void test_tex(int frames)
{
    static const GLfloat cover[6] = {-1, -1, 3, -1, -1, 3};
    GLuint p = link2(at_vs, tex_fs);
    GLint at;
    int f, c, k, bad = 0;
    if (!p) {
        check(0, "tex: links");
        return;
    }
    glUseProgram(p);
    at = glGetUniformLocation(p, "at");
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, cover);
    glEnableVertexAttribArray(0);
    glEnable(GL_SCISSOR_TEST);
    for (k = 0; k < NTEX; k++)
        tmake(&mt[k]);
    for (f = 0; f < frames; f++) {
        int busy = (int)rnd(4); /* 0: a change or two a frame; 3: many */
        glClear(GL_COLOR_BUFFER_BIT);
        if (!rnd(4)) {
            k = (int)rnd(NTEX);
            tdone(&mt[k]);
            tmake(&mt[k]);
        }
        for (c = 0; c < CELLS; c++) {
            struct mtex *m = &mt[rnd(NTEX)];
            const char *s = "none";
            int l, x, y;
            if (!rnd(busy == 0 ? 150 : busy == 1 ? 40 : busy == 2 ? 10 : 3))
                s = tchange(rnd(2) ? m : &mt[rnd(NTEX)]);
            if (!rnd(200)) {
                k = (int)rnd(NTEX);
                bad += tread(&mt[k], (int)rnd(mt[k].levels), s);
            }
            l = (int)rnd(m->levels);
            if (!m->known[l])
                l = 0;
            x = (int)rnd(m->w[l]);
            y = (int)rnd(m->h[l]);
            glBindTexture(GL_TEXTURE_2D, m->t);
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD_SGIS, (GLfloat)l);
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD_SGIS, (GLfloat)l);
            glUniform2f(at, ((GLfloat)x + 0.5f) / (GLfloat)m->w[l], ((GLfloat)y + 0.5f) / (GLfloat)m->h[l]);
            cell(c);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            memcpy(want[c].c, m->px[l] + ((ULONG)y * m->w[l] + x) * 4, 4);
            sprintf(want[c].what, "%s, %s %dx%d level %d at %d %d", s, m->f->name, m->w[0], m->h[0], l, x, y);
            maybe_flush();
        }
        bad += frame_right(f, 1);
        for (k = 0; k < NTEX; k++) /* each read whole or in part now and then */
            if (!rnd(6))
                bad += tread(&mt[k], (int)rnd(mt[k].levels), "after the frame");
    }
    glDisable(GL_SCISSOR_TEST);
    k = (int)glGetError();
    if (k)
        printf("     GL error %x\n", k);
    printf("     %d read-backs\n", treads);
    check(!bad && !k, "tex: every draw and read-back saw the textures as they were at its place");
    for (k = 0; k < NTEX; k++)
        tdone(&mt[k]);
    glDisableVertexAttribArray(0);
    glDeleteProgram(p);
}

/* ---- mesh: every value of a large static buffer's arrays, as colours */
#define MESH_N 11003 /* a prime: no layout ends on a strip's end; a pixel each */
struct mesh_arr { int n; GLenum type; GLboolean norm; int stride, off, elems; }; /* off + elems * MESH_N */
static const struct { const char *name; int bytes; struct mesh_arr a[4]; } mesh_lay[] = {
    {"36 bytes: 3 floats, 3, 2, 4 colour bytes", 36, {{3, GL_FLOAT, 0, 36, 0, 0}, {3, GL_FLOAT, 0, 36, 12, 0},
        {2, GL_FLOAT, 0, 36, 24, 0}, {4, GL_UNSIGNED_BYTE, 1, 36, 32, 0}}},
    {"22 bytes: 3 shorts, 3 normalized, 2, 4 bytes", 22, {{3, GL_SHORT, 0, 22, 0, 0}, {3, GL_UNSIGNED_SHORT, 1, 22, 6, 0},
        {2, GL_SHORT, 0, 22, 12, 0}, {4, GL_BYTE, 0, 22, 16, 0}}},
    {"52 bytes, the arrays in another order", 52, {{3, GL_FLOAT, 0, 52, 40, 0}, {3, GL_FIXED, 0, 52, 0, 0},
        {2, GL_UNSIGNED_SHORT, 1, 52, 12, 0}, {4, GL_FLOAT, 0, 52, 20, 0}}},
    {"one array after the other", 36, {{3, GL_FLOAT, 0, 0, 0, 0}, {3, GL_FLOAT, 0, 0, 0, 12},
        {2, GL_FIXED, 0, 0, 0, 24}, {4, GL_UNSIGNED_BYTE, 1, 0, 0, 32}}},
    {"27 bytes, at odd places", 27, {{3, GL_FLOAT, 0, 27, 1, 0}, {3, GL_UNSIGNED_BYTE, 0, 27, 13, 0},
        {2, GL_FIXED, 0, 27, 16, 0}, {1, GL_UNSIGNED_BYTE, 1, 27, 25, 0}}}};
static const char *mesh_vs =
    "attribute vec4 pos; attribute vec4 a0; attribute vec4 a1; attribute vec4 a2; attribute vec4 a3;\n"
    "uniform vec4 pick; varying vec4 v;\n"
    "void main() { v = a0 * pick.x + a1 * pick.y + a2 * pick.z + a3 * pick.w; gl_PointSize = 1.0;\n"
    "gl_Position = vec4(pos.xy, 0.0, 1.0); }\n";
static GLint mesh_at[4], mesh_pick;
static GLfloat mesh_pos[MESH_N][2];

static int mesh_es(const struct mesh_arr *a)
{
    return a->type == GL_FLOAT || a->type == GL_FIXED ? 4 : a->type == GL_BYTE || a->type == GL_UNSIGNED_BYTE ? 1 : 2;
}

/* Element i of an array in d */
static GLubyte *mesh_elem(const struct mesh_arr *a, GLubyte *d, ULONG i)
{
    return d + a->off + a->elems * MESH_N + i * (ULONG)(a->stride ? a->stride : a->n * mesh_es(a));
}

/* n vertices of values that are colours: 0 to 255 (127) in every type */
static void mesh_fill(int lay, GLubyte *d, ULONG first, ULONG n)
{
    ULONG i;
    int k, j;
    for (i = first; i < first + n; i++)
        for (k = 0; k < 4; k++) {
            const struct mesh_arr *a = &mesh_lay[lay].a[k];
            GLubyte *e = mesh_elem(a, d, i);
            for (j = 0; j < a->n; j++, e += mesh_es(a)) {
                ULONG c = rnd(a->type == GL_BYTE ? 128 : 256), x = c << 16;
                GLfloat f = (GLfloat)c;
                UWORD h = (UWORD)(a->norm ? c * 257 : c);
                if (mesh_es(a) == 1)
                    *e = (GLubyte)c;
                else if (mesh_es(a) == 2)
                    memcpy(e, &h, 2);
                else
                    memcpy(e, a->type == GL_FLOAT ? (void *)&f : (void *)&x, 4);
            }
        }
}

/* The colour component j of an element comes out as */
static int mesh_value(const struct mesh_arr *a, const GLubyte *e, int j)
{
    GLfloat f;
    UWORD h;
    e += j * mesh_es(a);
    if (mesh_es(a) == 1)
        return *e;
    if (mesh_es(a) == 2) {
        memcpy(&h, e, 2);
        return a->norm ? h / 257 : h;
    }
    if (a->type == GL_FIXED)
        return e[1];
    memcpy(&f, e, 4);
    return (int)f;
}

static void mesh_arrays(int lay, ULONG first)
{
    int k;
    for (k = 0; k < 4; k++) {
        const struct mesh_arr *a = &mesh_lay[lay].a[k];
        glVertexAttribPointer((GLuint)mesh_at[k], a->n, a->type, a->norm, a->stride,
                              (const void *)mesh_elem(a, 0, first));
    }
}

/* ---- prepare: OGLES2_CCT_PISTORM_PREPARE_TEXTURE and _PREPARE_VERTEX_ARRAY */
#ifndef GL_COMPRESSED_RGB_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT 0x83F0
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_ETC1_RGB8_OES
#define GL_ETC1_RGB8_OES 0x8D64
#endif

static void prepare_tex(GLuint t)
{
    aglSetParamsTags2(OGLES2_CCT_PISTORM_PREPARE_TEXTURE, (ULONG)t, TAG_DONE);
}

static void prepare_mesh(GLenum type)
{
    aglSetParamsTags2(OGLES2_CCT_PISTORM_PREPARE_VERTEX_ARRAY, (ULONG)type, TAG_DONE);
}

/* 256x256 textures whose every 4x4 block (RGBA8: every texel) has a colour of
 * its own, three levels, each block of each read back as a pixel */
#define PREP_N 256
static const char *prep_vs = "attribute vec4 pos; void main() { gl_Position = vec4(pos.xy, 0.0, 1.0); }\n";
static const char *prep_fs =
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n"
    "uniform sampler2D tex; uniform float size;\n"
    "void main() { gl_FragColor = texture2D(tex, (gl_FragCoord.xy * 4.0 - 0.5) / size); }\n";

/* Block (x, y) of level l: its RGB565 colour, for x and y to 63 */
static unsigned prep_565(int x, int y, int l)
{
    int r = (l & 1 ? y : x) & 31, g = (y + l * 21) & 63, b = ((x >> 5) * 16 + (l & 1 ? x : y) / 4 + l) & 31;
    return (unsigned)(r << 11 | g << 5 | b);
}

/* What the block's texels are: bs 4 RGBA8, 8 BC1, 16 BC3, 0 ETC1 (green's
 * lowest bit there is the modifier: 2 or 8 added to each) */
static void prep_rgb(unsigned c, int bs, int *q)
{
    int k;
    q[0] = (int)((c >> 11) << 3 | c >> 13);
    q[1] = (int)((c >> 5 & 63) << 2 | (c >> 9 & 3));
    q[2] = (int)((c & 31) << 3 | (c >> 2 & 7));
    if (bs)
        return;
    q[1] = (int)((c >> 6 & 31) << 3 | (c >> 8 & 7));
    for (k = 0; k < 3; k++)
        q[k] = q[k] + (c & 32 ? 8 : 2) > 255 ? 255 : q[k] + (c & 32 ? 8 : 2);
}

/* w by h blocks of level l from (bx, by) on into d, whose rows are `row` blocks long */
static void prep_blocks(GLubyte *d, int bs, int row, int bx, int by, int w, int h, int l)
{
    int x, y, i, q[3];
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            unsigned c = prep_565(bx + x, by + y, l);
            GLubyte *b = d + (y * row + x) * (bs ? bs : 8);
            if (bs == 4) {
                GLubyte t[4];
                prep_rgb(c, bs, q);
                t[0] = (GLubyte)q[0];
                t[1] = (GLubyte)q[1];
                t[2] = (GLubyte)q[2];
                t[3] = 255;
                for (i = 0; i < 16; i++)
                    memcpy(d + ((y * 4 + i / 4) * row * 4 + x * 4 + i % 4) * 4, t, 4);
                continue;
            }
            if (!bs) { /* both halves the same base, table 0 */
                b[0] = (GLubyte)((c >> 11) << 3);
                b[1] = (GLubyte)((c >> 6 & 31) << 3);
                b[2] = (GLubyte)((c & 31) << 3);
                b[3] = 2;
                b[4] = b[5] = 0;
                b[6] = b[7] = c & 32 ? 255 : 0;
                continue;
            }
            if (bs == 16) { /* opaque: both ends 255 */
                memset(b, 255, 8);
                b += 8;
            }
            b[0] = b[2] = (GLubyte)c; /* both ends the colour, little-endian */
            b[1] = b[3] = (GLubyte)(c >> 8);
            memset(b + 4, 0, 4);
        }
}

/* Every block of level l as prep_565 has it, but those of the box (from
 * block (3, 5), 10 by 7) as level `box`'s; read over the bitmap's lower left */
static int prep_level_is(GLuint p, int bs, int l, int box, const char *what)
{
    static const GLfloat cover[6] = {-1, -1, 3, -1, -1, 3};
    int n = (PREP_N >> l) / 4, x, y, c[3];
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD_SGIS, (GLfloat)l);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD_SGIS, (GLfloat)l);
    glUniform1f(glGetUniformLocation(p, "size"), (GLfloat)(PREP_N >> l));
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, cover);
    glEnableVertexAttribArray(0);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (y = 0; y < n; y++)
        for (x = 0; x < n; x++) {
            int in = x >= 3 && x < 13 && y >= 5 && y < 12;
            const GLubyte *q = px + (y * 64 + x) * 4;
            prep_rgb(prep_565(x, y, in ? box : l), bs, c);
            if (abs(q[0] - c[0]) > 1 || abs(q[1] - c[1]) > 1 || abs(q[2] - c[2]) > 1 || q[3] != 255) {
                printf("     %s: level %d, block (%d, %d) is %d %d %d %d, not %d %d %d 255\n", what, l, x, y, q[0],
                       q[1], q[2], q[3], c[0], c[1], c[2]);
                return 0;
            }
        }
    return 1;
}

static void prep_give(GLenum fmt, int bs, int l, const GLubyte *d)
{
    int n = PREP_N >> l, b = n / 4;
    if (bs == 4)
        glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, n, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, d);
    else
        glCompressedTexImage2D(GL_TEXTURE_2D, l, fmt, n, n, 0, b * b * (bs ? bs : 8), d);
}

static void prep_image(GLenum fmt, int bs, int l, GLubyte *d)
{
    int b = (PREP_N >> l) / 4;
    prep_blocks(d, bs, b, 0, 0, b, b, l);
    prep_give(fmt, bs, l, d);
}

static GLuint prep_texture(GLenum min)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

static void test_prepare_tex(void)
{
    static const struct {
        const char *name;
        GLenum fmt;
        int bs;
    } f[4] = {{"BC1", GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8},
              {"BC3", GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 16},
              {"ETC1", GL_ETC1_RGB8_OES, 0},
              {"RGBA8", GL_RGBA, 4}};
    GLubyte *d = malloc(PREP_N * PREP_N * 4);
    GLuint p = link2(prep_vs, prep_fs), t, t2;
    char msg[96];
    int k, way, l, ok, bs;
    if (!p || !d) {
        check(0, "prepare: links, memory");
        free(d);
        return;
    }
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "tex"), 0);
    for (k = 0; k < 4; k++)
        for (way = 0; way < 2; way++) {
            bs = f[k].bs;
            t = prep_texture(GL_NEAREST_MIPMAP_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL_SGIS, 2);
            for (l = 0; l < 3; l++) {
                prep_image(f[k].fmt, bs, l, d);
                if (way && l != 1) /* early, before levels 1 and 2 too: the copy made again */
                    prepare_tex(t);
            }
            for (ok = 1, l = 0; l < 3; l++)
                ok = ok && prep_level_is(p, bs, l, l, f[k].name);
            /* a box changed (ETC1 has no sub-images: the level given again) */
            if (!bs) {
                prep_blocks(d, bs, 64, 0, 0, 64, 64, 0);
                prep_blocks(d + (5 * 64 + 3) * 8, bs, 64, 3, 5, 10, 7, 3);
                prep_give(f[k].fmt, bs, 0, d);
            } else {
                prep_blocks(d, bs, 10, 3, 5, 10, 7, 3);
                if (bs == 4)
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 12, 20, 40, 28, GL_RGBA, GL_UNSIGNED_BYTE, d);
                else
                    glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 12, 20, 40, 28, f[k].fmt, 70 * bs, d);
            }
            if (way)
                prepare_tex(t);
            ok = ok && prep_level_is(p, bs, 0, 3, f[k].name) && prep_level_is(p, bs, 1, 1, f[k].name);
            sprintf(msg, "prepare: %s, 256x256, every block of 3 levels, %s", f[k].name,
                    way ? "prepared" : "at the draw");
            check(ok && glGetError() == GL_NO_ERROR, msg);
            glDeleteTextures(1, &t);
        }

    /* Given anew after it was prepared, before the first draw; changed in the job that drew it */
    t2 = prep_texture(GL_NEAREST);
    prep_image(GL_RGBA, 4, 0, d);
    t = prep_texture(GL_NEAREST);
    prep_image(GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 0, d);
    aglSetParamsTags2(OGLES2_CCT_PISTORM_PREPARE_TEXTURE, (ULONG)t, OGLES2_CCT_PISTORM_PREPARE_TEXTURE, (ULONG)t2,
                      OGLES2_CCT_PISTORM_PREPARE_TEXTURE, (ULONG)t, TAG_DONE);
    prep_image(GL_RGBA, 4, 0, d);
    ok = prep_level_is(p, 4, 0, 0, "BC1 then RGBA8");
    glDrawArrays(GL_TRIANGLES, 0, 3);
    prep_blocks(d, 4, 10, 3, 5, 10, 7, 3);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 12, 20, 40, 28, GL_RGBA, GL_UNSIGNED_BYTE, d);
    prepare_tex(t);
    ok = ok && prep_level_is(p, 4, 0, 3, "changed in the job");
    glBindTexture(GL_TEXTURE_2D, t2);
    ok = ok && prep_level_is(p, 4, 0, 0, "prepared while another was bound");
    check(ok && glGetError() == GL_NO_ERROR, "prepare: given anew after it, changed in the job that drew it, not bound");
    glDeleteTextures(1, &t);
    glDeleteTextures(1, &t2);

    /* Names that are no texture, no images, half a cube map, then all of it */
    prepare_tex(0);
    prepare_tex(0x7FFFFFFF);
    glGenTextures(1, &t);
    prepare_tex(t);
    glBindTexture(GL_TEXTURE_CUBE_MAP, t);
    prepare_tex(t);
    glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, d);
    prepare_tex(t);
    for (k = 1; k < 6; k++)
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + k, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, d);
    prepare_tex(t);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    glDeleteTextures(1, &t);
    prepare_tex(t); /* gone */
    check(glGetError() == GL_NO_ERROR, "prepare: no texture, no images, half a cube map, a whole one, a deleted name");
    glBindTexture(GL_TEXTURE_2D, 0);
    glDisableVertexAttribArray(0);
    glDeleteProgram(p);
    free(d);
}

/* 8 by 8 quads, each its own four vertices and colour (of variant v), in
 * three layouts and drawn with each index type and without; made at the draw
 * and prepared, the same changes between: every quad's colour read back. */
#define PM_QUADS 64
static void pm_color(int q, int v, GLubyte *c)
{
    c[0] = (GLubyte)(40 + (q * 37 + v * 71) % 200);
    c[1] = (GLubyte)(40 + (q * 59 + v * 23) % 200);
    c[2] = (GLubyte)(40 + (q * 83 + v * 131) % 200);
    c[3] = 255;
}

static const struct {
    const char *name;
    int stride, col; /* bytes a vertex, the colour's offset */
} pm_lay[3] = {{"float2 and ubyte4", 12, 8}, {"short2 and float4", 20, 4}, {"two buffers", 8, 0}};

/* The vertices of quads [q, q + n) in variant v, into d (positions) and e (the colours' buffer, layout 2) */
static void pm_vertices(int lay, int q, int n, int v, GLubyte *d, GLubyte *e)
{
    int i, k, j;
    for (i = 0; i < n; i++)
        for (k = 0; k < 4; k++, d += pm_lay[lay].stride, e += 4) {
            int qx = (q + i) % 8 + (k & 1), qy = (q + i) / 8 + (k >> 1);
            GLfloat xy[2], f[4];
            GLshort h[2];
            GLubyte c[4];
            xy[0] = (GLfloat)qx * 0.25f - 1.0f;
            xy[1] = (GLfloat)qy * 0.25f - 1.0f;
            pm_color(q + i, v, c);
            if (lay == 1) {
                h[0] = (GLshort)(xy[0] * 32767.0f);
                h[1] = (GLshort)(xy[1] * 32767.0f);
                for (j = 0; j < 4; j++)
                    f[j] = (GLfloat)c[j] / 255.0f;
                memcpy(d, h, 4);
                memcpy(d + 4, f, 16);
            } else {
                memcpy(d, xy, 8);
                memcpy(lay == 2 ? e : d + 8, c, 4);
            }
        }
}

static int pm_indices(GLenum type, void *d)
{
    static const GLubyte tri[6] = {0, 1, 2, 2, 1, 3};
    int i;
    for (i = 0; i < PM_QUADS * 6; i++) {
        GLuint x = (GLuint)(i / 6 * 4 + tri[i % 6]);
        if (type == GL_UNSIGNED_BYTE)
            ((GLubyte *)d)[i] = (GLubyte)x;
        else if (type == GL_UNSIGNED_SHORT)
            ((GLushort *)d)[i] = (GLushort)x;
        else
            ((GLuint *)d)[i] = x;
    }
    return type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : 4;
}

/* skip: a quad whose indices are all 0 (drawn without indices: left out) */
static void pm_draw(GLenum type, int skip)
{
    int q;
    if (type)
        glDrawElements(GL_TRIANGLES, PM_QUADS * 6, type, 0);
    else
        for (q = 0; q < PM_QUADS; q++)
            if (q != skip)
                glDrawArrays(GL_TRIANGLE_STRIP, q * 4, 4);
}

/* Each quad in the colour of its variant, var[q] (-1: black) */
static int pm_is(const signed char *var, const char *what)
{
    static const int at[3] = {1, 4, 6};
    int q, k;
    glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (q = 0; q < PM_QUADS; q++)
        for (k = 0; k < 3; k++) {
            const GLubyte *g = px + ((q / 8 * 8 + at[k]) * 64 + q % 8 * 8 + at[k]) * 4;
            GLubyte c[4] = {0, 0, 0, 0};
            if (var[q] >= 0)
                pm_color(q, var[q], c);
            if (abs(g[0] - c[0]) > 1 || abs(g[1] - c[1]) > 1 || abs(g[2] - c[2]) > 1) {
                printf("     %s: quad %d is %d %d %d, not %d %d %d\n", what, q, g[0], g[1], g[2], c[0], c[1], c[2]);
                return 0;
            }
        }
    return 1;
}

/* quads [q, q + n) to variant v, in the buffers and in var */
static void pm_change(int lay, const GLuint *bu, int q, int n, int v, signed char *var)
{
    static GLubyte d[PM_QUADS * 4 * 20], e[PM_QUADS * 4 * 4];
    pm_vertices(lay, q, n, v, d, e);
    glBindBuffer(GL_ARRAY_BUFFER, bu[0]);
    glBufferSubData(GL_ARRAY_BUFFER, q * 4 * pm_lay[lay].stride, n * 4 * pm_lay[lay].stride, d);
    if (lay == 2) {
        glBindBuffer(GL_ARRAY_BUFFER, bu[1]);
        glBufferSubData(GL_ARRAY_BUFFER, q * 16, n * 16, e);
    }
    while (n--)
        var[q++] = (signed char)v;
}

static void test_prepare_mesh(void)
{
    static const GLenum types[4] = {0, GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT, GL_UNSIGNED_INT};
    static GLubyte d[PM_QUADS * 4 * 20], e[PM_QUADS * 4 * 4];
    static GLuint idx[PM_QUADS * 6];
    static const GLuint none[6];
    signed char var[PM_QUADS];
    GLuint p = link2(col_vs, col_fs), bu[3];
    char msg[96];
    int lay, way, k, ok, is;
    if (!p) {
        check(0, "prepare a mesh: links");
        return;
    }
    glUseProgram(p);
    glViewport(0, 0, 64, 64);
    for (lay = 0; lay < 4; lay++) /* 3: layout 0, its vertices GL_DYNAMIC_DRAW (nothing to prepare) */
        for (way = 0; way < 2; way++) {
            int l = lay % 3, st = pm_lay[l].stride;
            GLenum use = lay == 3 ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW;
            for (ok = 1, k = 0; k < 4 && ok; k++) {
                glGenBuffers(3, bu);
                memset(var, 0, sizeof(var));
                pm_vertices(l, 0, PM_QUADS, 0, d, e);
                glBindBuffer(GL_ARRAY_BUFFER, bu[0]);
                glBufferData(GL_ARRAY_BUFFER, PM_QUADS * 4 * st, d, use);
                glVertexAttribPointer(0, 2, l == 1 ? GL_SHORT : GL_FLOAT, l == 1, st, 0);
                if (l == 2) {
                    glBindBuffer(GL_ARRAY_BUFFER, bu[1]);
                    glBufferData(GL_ARRAY_BUFFER, sizeof(e), e, use);
                }
                glVertexAttribPointer(1, 4, l == 1 ? GL_FLOAT : GL_UNSIGNED_BYTE, l != 1, l == 2 ? 4 : st,
                                      (const void *)(ULONG)pm_lay[l].col);
                glEnableVertexAttribArray(0);
                glEnableVertexAttribArray(1);
                is = 0;
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
                if (types[k]) {
                    is = pm_indices(types[k], idx);
                    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, bu[2]);
                    glBufferData(GL_ELEMENT_ARRAY_BUFFER, PM_QUADS * 6 * is, idx, GL_STATIC_DRAW);
                }
                if (way)
                    prepare_mesh(types[k]);
                /* changed before the first draw: colours, and quad 5 gone */
                pm_change(l, bu, 20, 10, 1, var);
                if (is)
                    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 5 * 6 * is, 6 * is, none);
                var[5] = -1;
                if (way && (k & 1)) /* the others: the draw takes the change up */
                    prepare_mesh(types[k]);
                glClear(GL_COLOR_BUFFER_BIT);
                pm_draw(types[k], 5);
                ok = pm_is(var, pm_lay[l].name);
                /* changed in the job that drew it, prepared there too */
                pm_draw(types[k], 5);
                pm_change(l, bu, 33, 7, 2, var);
                if (way)
                    prepare_mesh(types[k]);
                glClear(GL_COLOR_BUFFER_BIT);
                pm_draw(types[k], 5);
                /* what is drawn stays as it was: prepared and changed in the job still open
                 * (colours, and quad 9 gone), then after it was given to the GPU */
                if (way)
                    prepare_mesh(types[k]);
                {
                    signed char later[PM_QUADS];
                    memcpy(later, var, sizeof(later));
                    pm_change(l, bu, 0, 4, 3, later);
                    if (is) {
                        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 9 * 6 * is, 6 * is, none);
                        later[9] = -1;
                    }
                    glFlush();
                    if (way)
                        prepare_mesh(types[k]);
                    pm_change(l, bu, 60, 4, 3, later);
                    ok = ok && pm_is(var, "changed after the draw");
                    memcpy(var, later, sizeof(var));
                }
                glClear(GL_COLOR_BUFFER_BIT);
                pm_draw(types[k], 5);
                ok = ok && pm_is(var, "changed after the flush");
                /* new data, as large */
                pm_vertices(l, 0, PM_QUADS, 4, d, e);
                glBindBuffer(GL_ARRAY_BUFFER, bu[0]);
                glBufferData(GL_ARRAY_BUFFER, PM_QUADS * 4 * st, d, use);
                if (l == 2) {
                    glBindBuffer(GL_ARRAY_BUFFER, bu[1]);
                    glBufferData(GL_ARRAY_BUFFER, sizeof(e), e, use);
                }
                memset(var, 4, sizeof(var));
                var[5] = -1;
                if (is)
                    var[9] = -1;
                if (way)
                    prepare_mesh(types[k]);
                glClear(GL_COLOR_BUFFER_BIT);
                pm_draw(types[k], 5);
                ok = ok && pm_is(var, "given anew");
                glDeleteBuffers(3, bu);
            }
            sprintf(msg, "prepare a mesh: %s%s, each index type and none, %s", pm_lay[l].name,
                    lay == 3 ? " (dynamic)" : "", way ? "prepared" : "at the draw");
            check(ok && glGetError() == GL_NO_ERROR, msg);
        }

    /* No arrays, a value that is no index type, buffers without data or with less than a
     * vertex, prepared for other index types than the one drawn with */
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    prepare_mesh(GL_UNSIGNED_SHORT);
    prepare_mesh(GL_FLOAT);
    glGenBuffers(3, bu);
    glBindBuffer(GL_ARRAY_BUFFER, bu[0]);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 12, 0);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, bu[2]);
    prepare_mesh(GL_UNSIGNED_SHORT);
    glBufferData(GL_ARRAY_BUFFER, 4, d, GL_STATIC_DRAW);
    prepare_mesh(GL_UNSIGNED_SHORT);
    ok = glGetError() == GL_NO_ERROR;
    memset(var, 0, sizeof(var));
    pm_vertices(0, 0, PM_QUADS, 0, d, e);
    is = pm_indices(GL_UNSIGNED_SHORT, idx);
    glBufferData(GL_ARRAY_BUFFER, PM_QUADS * 4 * 12, d, GL_STATIC_DRAW);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, PM_QUADS * 6 * is, idx, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 12, (const void *)8);
    glEnableVertexAttribArray(1);
    prepare_mesh(GL_UNSIGNED_INT);
    prepare_mesh(GL_UNSIGNED_BYTE);
    glClear(GL_COLOR_BUFFER_BIT);
    pm_draw(GL_UNSIGNED_SHORT, -1);
    ok = ok && pm_is(var, "another type");
    check(ok && glGetError() == GL_NO_ERROR, "prepare a mesh: nothing there, no index type, another one");
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDeleteBuffers(3, bu);
    glDeleteProgram(p);
    glViewport(0, 0, W, H);
}

static int mesh_prepared; /* test_mesh: each layout prepared before its draws */

/* Array k of n vertices drawn, each a pixel: read back into px */
static void mesh_draw(int k, GLboolean norm, ULONG n)
{
    GLfloat u[4] = {0, 0, 0, 0};
    u[k] = norm ? 1.0f : 1.0f / 255.0f;
    glUniform4fv(mesh_pick, 1, u);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_POINTS, 0, (GLsizei)n);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

/* The vertices from `first` of the arrays on, n of them, against d */
static int mesh_right(int lay, GLubyte *d, ULONG first, ULONG n, const char *what)
{
    ULONG i, bad = 0;
    int k, j;
    if (mesh_prepared)
        prepare_mesh(0);
    for (k = 0; k < 4; k++) {
        const struct mesh_arr *a = &mesh_lay[lay].a[k];
        mesh_draw(k, a->norm, n);
        for (i = 0; i < n; i++)
            for (j = 0; j < 3 || (j < 4 && a->n == 4); j++) {
                int w = j < a->n ? mesh_value(a, mesh_elem(a, d, first + i), j) : 0;
                if (px[i * 4 + j] != w && bad++ < 3)
                    printf("     %s, %s: vertex %lu array %d.%d: %d, not %d\n", mesh_lay[lay].name, what,
                           (unsigned long)i, k, j, px[i * 4 + j], w);
            }
    }
    return !bad;
}

static void test_mesh(int prepared)
{
    const ULONG strip = 128UL << 10;
    GLubyte *d = malloc(52UL * MESH_N + 64);
    GLuint p = link2(mesh_vs, col_fs), b;
    char msg[120];
    int lay, ok, k, i, j;
    if (!p || !d) {
        check(0, "mesh: links, memory");
        free(d);
        return;
    }
    mesh_prepared = prepared;
    glUseProgram(p);
    mesh_pick = glGetUniformLocation(p, "pick");
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    for (i = 0; i < MESH_N; i++) {
        mesh_pos[i][0] = ((GLfloat)(i % W) + 0.5f) / (W / 2) - 1.0f;
        mesh_pos[i][1] = ((GLfloat)(i / W) + 0.5f) / (H / 2) - 1.0f;
    }
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, mesh_pos);
    glEnableVertexAttribArray(0);
    for (k = 0; k < 4; k++) {
        char name[3] = {'a', (char)('0' + k), 0};
        mesh_at[k] = glGetAttribLocation(p, name);
        glEnableVertexAttribArray((GLuint)mesh_at[k]);
    }
    for (lay = 0; lay < (int)(sizeof(mesh_lay) / sizeof(mesh_lay[0])); lay++) {
        ULONG bytes = (ULONG)mesh_lay[lay].bytes, size = bytes * MESH_N + 5, v; /* 5 bytes that are no vertex */
        memset(d, 0x11, size);
        mesh_fill(lay, d, 0, MESH_N);
        glGenBuffers(1, &b);
        glBindBuffer(GL_ARRAY_BUFFER, b);
        mesh_arrays(lay, 0);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)size, d, GL_STATIC_DRAW);
        ok = mesh_right(lay, d, 0, MESH_N, "new");
        /* changed around the first strip's end, all of it given */
        mesh_fill(lay, d, strip / bytes - 40, 200);
        glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)size, d);
        ok = ok && mesh_right(lay, d, 0, MESH_N, "changed");
        /* a few bytes there given alone, and the last ones */
        glFinish(); /* no job reads the copies: patched in place */
        v = strip / bytes - 3;
        if (mesh_lay[lay].a[0].stride) {
            mesh_fill(lay, d, v, 9);
            mesh_fill(lay, d, MESH_N - 1, 1);
        } else
            for (i = 0; i < 9 * (int)bytes; i += 4) /* the second array's floats lie there */
                *(GLfloat *)(void *)(d + v * bytes + i) = (GLfloat)rnd(256);
        glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(v * bytes), (GLsizeiptr)(9 * bytes), d + v * bytes);
        glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(size - 5 - bytes), (GLsizeiptr)(bytes + 5), d + size - 5 - bytes);
        ok = ok && mesh_right(lay, d, 0, MESH_N, "changed in place");
        /* given anew, the arrays from a later vertex on */
        mesh_fill(lay, d, 0, MESH_N);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)size, d, GL_STATIC_DRAW);
        mesh_arrays(lay, 1234);
        ok = ok && mesh_right(lay, d, 1234, MESH_N - 1234, "from a later vertex on");
        sprintf(msg, "mesh: %s%s", mesh_lay[lay].name, prepared ? ", prepared" : "");
        check(ok && glGetError() == GL_NO_ERROR, msg);
        glDeleteBuffers(1, &b);
    }
    /* More layouts than a buffer keeps copies for (8): the last array's place moves */
    mesh_fill(0, d, 0, MESH_N);
    glGenBuffers(1, &b);
    glBindBuffer(GL_ARRAY_BUFFER, b);
    mesh_arrays(0, 0);
    glBufferData(GL_ARRAY_BUFFER, 36L * MESH_N, d, GL_STATIC_DRAW);
    for (ok = 1, k = 0; k < 14 && ok; k++) {
        int c = k * 5 % 33;
        glVertexAttribPointer((GLuint)mesh_at[3], 4, GL_UNSIGNED_BYTE, GL_TRUE, 36, (const void *)(ULONG)c);
        if (prepared)
            prepare_mesh(0);
        mesh_draw(3, 1, MESH_N);
        for (i = 0; i < MESH_N && ok; i++)
            for (j = 0; j < 4 && ok; j++)
                if (px[i * 4 + j] != d[i * 36 + c + j]) {
                    printf("     layout %d: vertex %d component %d: %d, not %d\n", k, i, j, px[i * 4 + j],
                           d[i * 36 + c + j]);
                    ok = 0;
                }
        mesh_draw(1, 0, MESH_N);
        for (i = 0; i < MESH_N && ok; i++)
            if (px[i * 4 + 2] != mesh_value(&mesh_lay[0].a[1], d + i * 36 + 12, 2)) {
                printf("     layout %d: vertex %d of the second array\n", k, i);
                ok = 0;
            }
    }
    check(ok && glGetError() == GL_NO_ERROR,
          prepared ? "mesh: more layouts than copies kept, prepared" : "mesh: more layouts than copies kept");
    glDeleteBuffers(1, &b);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDisableVertexAttribArray(0);
    for (k = 0; k < 4; k++)
        glDisableVertexAttribArray((GLuint)mesh_at[k]);
    glDeleteProgram(p);
    free(d);
}

/* ---- refill: a block a draw, all in one frame */
#define REFILLS 600
static void test_refill(struct BitMap *bm)
{
    static const GLfloat cover[6] = {-1, -1, 3, -1, -1, 3};
    static GLfloat v[1024][6]; /* 24 KB: a triangle first, the rest never drawn */
    char msg[160];
    ULONG before, after, err = 0;
    LONG t;
    GLuint p, b;
    int k, c, bad;
    void *ctx;
    before = AvailMem(MEMF_ANY);
    ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, OGLES2_CCT_VSYNC, FALSE, TAG_DONE);
    if (!ctx) {
        check(0, "refill: a context of its own");
        return;
    }
    aglMakeCurrent(ctx);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glEnable(GL_SCISSOR_TEST);
    if ((p = link2(col_vs, col_fs)) != 0) {
        glUseProgram(p);
        glGenBuffers(1, &b);
        glBindBuffer(GL_ARRAY_BUFFER, b);
        glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 24, 0);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 24, (const void *)8);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glClear(GL_COLOR_BUFFER_BIT);
        t = ms();
        for (k = 0; k < REFILLS; k++) {
            c = k % CELLS;
            want[c].c[0] = (GLubyte)rnd(256);
            want[c].c[1] = (GLubyte)rnd(256);
            want[c].c[2] = (GLubyte)rnd(256);
            want[c].c[3] = 255;
            sprintf(want[c].what, "draw %d", k);
            for (bad = 0; bad < 3; bad++) {
                v[bad][0] = cover[2 * bad];
                v[bad][1] = cover[2 * bad + 1];
                v[bad][2] = want[c].c[0] / 255.0f;
                v[bad][3] = want[c].c[1] / 255.0f;
                v[bad][4] = want[c].c[2] / 255.0f;
                v[bad][5] = 1.0f;
            }
            glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
            cell(c);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        t = ms() - t;
        bad = frame_right(0, 1);
        sprintf(msg, "refill: a static buffer given again before each of %d draws of a frame, %d cells wrong (0), %ld ms",
                REFILLS, bad, (long)t);
        check(!bad && glGetError() == GL_NO_ERROR, msg);
        glDeleteBuffers(1, &b);
        glDeleteProgram(p);
    } else
        check(0, "refill: links");
    aglDestroyContext(ctx);
    after = AvailMem(MEMF_ANY);
    sprintf(msg, "refill: the context's end returns the memory (%ld bytes less)", (long)before - (long)after);
    check((long)before - (long)after < 1024 * 1024, msg);
}

int main(int argc, char **argv)
{
    LONG t0 = ms();
    struct BitMap *bm = 0;
    void *ctx = 0;
    ULONG err = 0;
    const char *only = 0;
    int i, frames = 0, rc = 20;
    for (i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "TEST=", 5))
            only = argv[i] + 5;
        else if (!strncmp(argv[i], "SEED=", 5))
            seed = (ULONG)atol(argv[i] + 5) * 2654435UL + 1;
        else if (!strncmp(argv[i], "FRAMES=", 7))
            frames = atoi(argv[i] + 7);
    }
    if (only && !strcmp(only, "all"))
        only = 0;
    if ((GfxBase = (struct GfxBase *)OpenLibrary((STRPTR) "graphics.library", 39)))
        bm = AllocBitMap(W, H, 32, BMF_MINPLANES | BMF_SPECIALFMT | SHIFT_PIXFMT(PIXFMT_BGRA32), 0);
    if (!bm || !OGLES2Open()) {
        printf("needs a 32-bit bitmap and %s\n", OGLES2NAME);
        goto out;
    }
    printf("m10_change: %s", (const char *)OGLES2Base->lib_IdString);
    ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, OGLES2_CCT_VSYNC, FALSE, TAG_DONE);
    if (!ctx) {
        printf("aglCreateContext2 failed (%lu)\n", (unsigned long)err);
        goto out;
    }
    aglMakeCurrent(ctx);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (!only || !strcmp(only, "ranges"))
        test_ranges();
    if (!only || !strcmp(only, "place"))
        test_place();
    if (!only || !strcmp(only, "reuse"))
        test_reuse();
    if (!only || !strcmp(only, "vbo"))
        test_vbo(frames ? frames : 60);
    if (!only || !strcmp(only, "tex"))
        test_tex(frames ? frames : 60);
    if (!only || !strcmp(only, "mesh"))
        test_mesh(0);
    if (!only || !strcmp(only, "prepare")) {
        test_prepare_tex();
        test_prepare_mesh();
        test_mesh(1);
    }
    aglDestroyContext(ctx);
    ctx = 0;
    if (!only || !strcmp(only, "refill"))
        test_refill(bm);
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
