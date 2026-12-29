/*
 * M6 test: 4x MSAA on the default framebuffer (OGLES2_CCT_PISTORM_MSAA, plan
 * 7.2), on a hidden 256x128 bitmap with D24S8. Nothing to watch.
 *   usage: m6_msaa
 *   queries   GL_SAMPLE_BUFFERS 1, GL_SAMPLES 4; 0 and 0 in an FBO and
 *             without the tag
 *   edges     a slanted white triangle on black: pixels along its edge
 *             between black and white (antialiased), none without MSAA
 *   coverage  glSampleCoverage(0.5): half the samples, about grey; inverted,
 *             the other half (both together white)
 *   split     glReadPixels between two depth-tested triangles: the frame
 *             goes on in a second job with its depth (all four samples)
 *   stencil   stencil drawn, read back, a colour-only clear read back: the
 *             job between the two flushes draws nothing, yet the stencil
 *             outlives both (dEQP-GLES2 multisample.stencil)
 *   fbo       a framebuffer object in an MSAA context: single-sampled, drawn
 *             and sampled as before
 *   samples   random scenes (triangles tested, blended and with a sample
 *             coverage, clears of all or a part) drawn in one piece, then
 *             rendered in several (glReadPixels, glFlush, glFinish, a
 *             framebuffer object in between): the same picture to the bit,
 *             in each depth format and four sizes (the bitmap changed). The
 *             colour's four samples must outlive the flushes (until 1.5
 *             they were averaged; the test is ogles3's of 2026-12-26). The
 *             coverage only on the Pi 4: with it a few pixels are random on
 *             the Pi 3, whole frames too (the chip's, Mesa's driver has it:
 *             PI3_PLAN.md 11.4)
 *   outside   what others write into the bitmap between two such parts, or
 *             between two frames, stays: another context, the program itself
 *             (between frames)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <exec/memory.h>
#include <graphics/gfx.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <proto/ogles2.h>
#include "../common/smooth_shaders.h"
#include "../common/tex_shaders.h"

#ifndef OGLES2_CCT_PISTORM_MSAA
#define OGLES2_CCT_PISTORM_MSAA (OGLES2_CCT_PISTORM_MIN + 5)
#endif

struct GfxBase *GfxBase;
struct Library *CyberGfxBase;
static int failures, checks;
static GLuint smooth, tex1;
#define W 256
#define H 128

static const GLfloat identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

static void check(int ok, const char *what)
{
    checks++;
    if (!ok)
        failures++;
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
}

static GLuint link(const char *vs, const char *fs, const char *a0, const char *a1)
{
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p;
    GLint ok = 0;
    glShaderSource(v, 1, &vs, 0);
    glShaderSource(f, 1, &fs, 0);
    glCompileShader(v);
    glCompileShader(f);
    p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, a0);
    glBindAttribLocation(p, 1, a1);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

static void programs(void)
{
    smooth = link(smooth_vs, smooth_fs, "a_position", "a_color");
    tex1 = link(tex1_vs, tex1_fs, "a_position", "a_texcoord");
    glUseProgram(smooth);
    glUniformMatrix4fv(glGetUniformLocation(smooth, "u_mvp"), 1, GL_FALSE, identity);
    glUseProgram(tex1);
    glUniform1i(glGetUniformLocation(tex1, "u_tex"), 0);
}

/* A triangle (NDC) at depth z, one colour. */
static void tri(const GLfloat *xy, float z, float r, float g, float b)
{
    GLfloat v[9];
    int i;
    for (i = 0; i < 3; i++) {
        v[i * 3] = xy[i * 2];
        v[i * 3 + 1] = xy[i * 2 + 1];
        v[i * 3 + 2] = z;
    }
    glUseProgram(smooth);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, v);
    glEnableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glVertexAttrib4f(1, r, g, b, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

static void full(float z, float r, float g, float b)
{
    static const GLfloat a[6] = {-1, -1, 1, -1, -1, 1}, c[6] = {1, -1, 1, 1, -1, 1};
    tri(a, z, r, g, b);
    tri(c, z, r, g, b);
}

/* Red channel of the bound framebuffer at (x, y), GL coordinates. */
static int red(int x, int y)
{
    GLubyte p[4] = {0, 0, 0, 0};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return p[0];
}

/* The whole screen read back: how many red values are strictly between
 * 16 and 239 (an edge's mixes). */
static int mixed_pixels(void)
{
    GLubyte *p = malloc(W * H * 4);
    int i, n = 0;
    if (!p)
        return -1;
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, p);
    for (i = 0; i < W * H; i++)
        if (p[i * 4] > 16 && p[i * 4] < 239)
            n++;
    free(p);
    return n;
}

static void *context(struct BitMap *bm, ULONG msaa)
{
    ULONG err = 0;
    void *ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, OGLES2_CCT_DEPTH, 24,
                                      OGLES2_CCT_STENCIL, 8, OGLES2_CCT_PISTORM_MSAA, msaa, TAG_DONE);
    if (ctx) {
        aglMakeCurrent(ctx);
        programs();
    } else {
        printf("FAIL: a bitmap context, MSAA %lu (error %lu)\n", (unsigned long)msaa, (unsigned long)err);
    }
    return ctx;
}

/* ---- samples: the same scene whole and in parts ---- */

static unsigned long rs, rsplit;
static int no_coverage; /* the Pi 3 */
static int rnd(unsigned long *st, int n)
{
    *st = *st * 1103515245UL + 12345UL;
    return (int)(((*st >> 16) & 0x7fff) % (unsigned long)n);
}
static GLfloat rf(void) { return (GLfloat)rnd(&rs, 1000) * 0.0022f - 1.1f; }

static GLuint side_tex, side_fbo;
static void side_make(void)
{
    glGenTextures(1, &side_tex);
    glBindTexture(GL_TEXTURE_2D, side_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &side_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, side_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, side_tex, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
static void side_free(void)
{
    glDeleteFramebuffers(1, &side_fbo);
    glDeleteTextures(1, &side_tex);
}

static const GLfloat slant_left[6] = {-0.9f, -0.9f, -0.2f, -0.8f, -0.6f, 0.9f};
static const GLfloat small[6] = {-0.5f, -0.5f, 0.5f, -0.5f, 0, 0.5f};

/* The frame so far is rendered. */
static void split(int kind, int w, int h)
{
    GLubyte p[4];
    switch (kind) {
    case 0: glReadPixels(w / 2, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p); break;
    case 1: glFlush(); break;
    case 2: glFinish(); break;
    default:
        glBindFramebuffer(GL_FRAMEBUFFER, side_fbo);
        glViewport(0, 0, 32, 32);
        tri(small, 0, 1, 1, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, w, h);
        break;
    }
}

/* 48 steps from `seed`; parts: about one step in four followed by a split. */
static int scene(unsigned long seed, int w, int h, int parts)
{
    int i, k, n = 0;
    rs = seed;
    rsplit = seed ^ 0x5a5a5a5aUL;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SAMPLE_COVERAGE);
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, w, h);
    glClearColor(0.1f, 0.2f, 0.3f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    for (i = 0; i < 48; i++) {
        int op = rnd(&rs, 16);
        if (op == 0) {
            glClear(GL_DEPTH_BUFFER_BIT);
        } else if (op == 1 || (op == 2 && i < 16)) { /* a part, or all of it early on */
            if (op == 1) {
                glEnable(GL_SCISSOR_TEST);
                glScissor(rnd(&rs, w), rnd(&rs, h), w / 5 + 1, h / 5 + 1);
            }
            glClearColor((GLfloat)rnd(&rs, 5) * 0.25f, 0.5f, 0.25f, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glDisable(GL_SCISSOR_TEST);
        } else {
            GLfloat v[6], r, g, b, a, z;
            for (k = 0; k < 6; k++)
                v[k] = rf();
            if (rnd(&rs, 2)) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
            if (rnd(&rs, 3) == 0) glEnable(GL_BLEND); else glDisable(GL_BLEND);
            if (rnd(&rs, 2)) glEnable(GL_SAMPLE_COVERAGE); else glDisable(GL_SAMPLE_COVERAGE);
            if (no_coverage)
                glDisable(GL_SAMPLE_COVERAGE);
            k = rnd(&rs, 5);
            glSampleCoverage((GLfloat)k * 0.25f, rnd(&rs, 2) ? GL_TRUE : GL_FALSE);
            glDepthFunc(GL_LEQUAL);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            r = (GLfloat)rnd(&rs, 256) / 255.0f;
            g = (GLfloat)rnd(&rs, 256) / 255.0f;
            b = (GLfloat)rnd(&rs, 256) / 255.0f;
            a = (GLfloat)rnd(&rs, 256) / 255.0f;
            z = rf() * 0.8f;
            {
                GLfloat p[9];
                for (k = 0; k < 3; k++) {
                    p[k * 3] = v[k * 2];
                    p[k * 3 + 1] = v[k * 2 + 1];
                    p[k * 3 + 2] = z;
                }
                glUseProgram(smooth);
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, p);
                glEnableVertexAttribArray(0);
                glDisableVertexAttribArray(1);
                glVertexAttrib4f(1, r, g, b, a);
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
        }
        if (parts && rnd(&rsplit, 4) == 0) {
            split(rnd(&rsplit, 4), w, h);
            n++;
            if (rnd(&rsplit, 4) == 0) /* and a part that draws nothing */
                split(1 + rnd(&rsplit, 2), w, h);
        }
    }
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SAMPLE_COVERAGE);
    return n;
}

/* Scenes `from` on; the pixels that differ, and the splits made. */
static long scenes(int w, int h, int from, int count, long *splits)
{
    GLubyte *p1 = malloc((size_t)w * h * 4), *p2 = malloc((size_t)w * h * 4);
    long diff = 0;
    int i, k;
    for (i = from; p1 && p2 && i < from + count; i++) {
        unsigned long seed = 77777UL * (unsigned long)(i + 1);
        scene(seed, w, h, 0);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, p1);
        *splits += scene(seed, w, h, 1);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, p2);
        for (k = 0; k < w * h; k++)
            if (memcmp(p1 + k * 4, p2 + k * 4, 4))
                diff++;
        if (i & 1)
            aglSwapBuffers();
    }
    if (!p1 || !p2)
        diff = -1;
    free(p1);
    free(p2);
    return diff;
}

static struct BitMap *bitmap(int w, int h)
{
    return AllocBitMap((ULONG)w, (ULONG)h, 32, BMF_MINPLANES | BMF_SPECIALFMT | SHIFT_PIXFMT(PIXFMT_BGRA32), 0);
}

static void samples_test(void)
{
    /* the last two without MSAA: the same splits, never a difference */
    static const int depth[6] = {24, 16, 32, 0, 24, 16}, msaa[6] = {4, 4, 4, 4, 0, 0};
    static const int size[4][2] = {{256, 128}, {640, 480}, {33, 17}, {250, 131}};
    struct BitMap *bm[4];
    char msg[160];
    int d, k;
    for (k = 0; k < 4; k++)
        bm[k] = bitmap(size[k][0], size[k][1]);
    for (d = 0; d < 6 && bm[0] && bm[1] && bm[2] && bm[3]; d++) {
        ULONG err = 0;
        void *ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm[0], OGLES2_CCT_DEPTH, (ULONG)depth[d],
                                          OGLES2_CCT_STENCIL, depth[d] == 24 ? 8UL : 0UL, OGLES2_CCT_PISTORM_MSAA,
                                          (ULONG)msaa[d], TAG_DONE);
        if (!ctx) {
            sprintf(msg, "samples: a context with depth %d (error %lu)", depth[d], (unsigned long)err);
            check(0, msg);
            continue;
        }
        aglMakeCurrent(ctx);
        programs();
        side_make();
        no_coverage = strstr((const char *)glGetString(GL_RENDERER), "VideoCore IV") != 0;
        for (k = 0; k < 4; k++) {
            long splits = 0, diff;
            if (k)
                aglSetBitmap(bm[k]);
            diff = scenes(size[k][0], size[k][1], d * 100 + k * 10, 6, &splits);
            sprintf(msg, "samples: %s, depth %d, %dx%d: 6 scenes in %ld parts more, %ld pixels differ (0)",
                    msaa[d] ? "4x" : "no MSAA", depth[d], size[k][0], size[k][1], splits, diff);
            check(diff == 0 && splits > 20, msg);
        }
        side_free();
        glDeleteProgram(smooth);
        glDeleteProgram(tex1);
        check(glGetError() == GL_NO_ERROR, "samples: no GL error");
        aglDestroyContext(ctx);
    }
    for (k = 0; k < 4; k++)
        if (bm[k])
            FreeBitMap(bm[k]);
}

/* ---- outside: the bitmap written by others ---- */

static int pixel(int x, int y, int r, int g, int b)
{
    GLubyte p[4] = {9, 9, 9, 9};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return p[0] == r && p[1] == g && p[2] == b;
}

static void outside_test(struct BitMap *bm)
{
    static const GLfloat right[6] = {0.4f, -0.9f, 0.9f, -0.8f, 0.6f, 0.9f};
    static const GLfloat mid[6] = {-0.1f, -0.5f, 0.2f, -0.5f, 0.05f, 0.5f};
    char msg[160];
    void *a, *b;
    int ok1, ok2, ok3;
    /* Another context on the same bitmap */
    if (!(a = context(bm, 4)))
        return;
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    tri(slant_left, 0, 1, 0, 0);
    glFinish();
    if ((b = context(bm, 4))) {
        GLuint sb = smooth, tb = tex1;
        tri(right, 0, 0, 1, 0); /* on the picture it finds */
        glFinish();
        aglMakeCurrent(a);
        programs();
        tri(mid, 0, 0, 0, 1);
        ok1 = pixel(W * 22 / 100, H / 4, 255, 0, 0);
        ok2 = pixel(W * 81 / 100, H / 4, 0, 255, 0);
        ok3 = pixel(W * 52 / 100, H / 2, 0, 0, 255);
        sprintf(msg, "outside: what another context drew between two parts stays (%d %d %d: 1 1 1)", ok1, ok2, ok3);
        check(ok1 && ok2 && ok3, msg);
        aglMakeCurrent(b);
        glDeleteProgram(sb);
        glDeleteProgram(tb);
        aglDestroyContext(b);
        aglMakeCurrent(a);
    }
    /* The program itself, between two frames */
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    tri(slant_left, 0, 1, 0, 0);
    glFinish();
    tri(mid, 0, 0, 0, 1);
    aglSwapBuffers();
    glFinish();
    {
        struct RastPort rp;
        InitRastPort(&rp);
        rp.BitMap = bm;
        FillPixelArray(&rp, W * 3 / 4, H / 4, W / 8, H / 2, 0x00ff00ffUL);
    }
    tri(small, 0, 1, 1, 0);
    glFlush();
    tri(small, 0, 0, 1, 1);
    ok1 = pixel(W * 22 / 100, H / 4, 255, 0, 0);
    ok2 = pixel(W * 80 / 100, H / 2, 255, 0, 255);
    ok3 = pixel(W / 2, H / 2, 0, 255, 255);
    sprintf(msg, "outside: what the program drew between two frames stays (%d %d %d: 1 1 1)", ok1, ok2, ok3);
    check(ok1 && ok2 && ok3, msg);
    glDeleteProgram(smooth);
    glDeleteProgram(tex1);
    check(glGetError() == GL_NO_ERROR, "outside: no GL error");
    aglDestroyContext(a);
}

static const GLfloat slant[6] = {-0.9f, -0.9f, 0.9f, -0.6f, -0.2f, 0.9f};

int main(void)
{
    struct BitMap *bm;
    void *ctx;
    GLint sb = -1, sm = -1;
    ULONG before, after;
    int plain_mixed, msaa_mixed, a, b, c;
    char msg[160];
    printf("ogles2 M6: 4x MSAA on the default framebuffer\n");
    GfxBase = (struct GfxBase *)OpenLibrary((STRPTR) "graphics.library", 39);
    CyberGfxBase = OpenLibrary((STRPTR) "cybergraphics.library", 40);
    if (!GfxBase || !CyberGfxBase || !OGLES2Open()) {
        printf("needs graphics 39, cybergraphics 40 and %s\n", OGLES2NAME);
        return 20;
    }
    bm = AllocBitMap(W, H, 32, BMF_MINPLANES | BMF_SPECIALFMT | SHIFT_PIXFMT(PIXFMT_BGRA32), 0);
    before = AvailMem(MEMF_ANY);
    if (!bm)
        return 20;

    /* Without MSAA first: the edge's pixels are black or white. */
    if (!(ctx = context(bm, 0)))
        return 20;
    glGetIntegerv(GL_SAMPLE_BUFFERS, &sb);
    glGetIntegerv(GL_SAMPLES, &sm);
    sprintf(msg, "no MSAA: GL_SAMPLE_BUFFERS %ld, GL_SAMPLES %ld (0, 0)", (long)sb, (long)sm);
    check(sb == 0 && sm == 0, msg);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    tri(slant, 0, 1, 1, 1);
    plain_mixed = mixed_pixels();
    sprintf(msg, "no MSAA: the slanted edge has %d mixed pixels (0)", plain_mixed);
    check(plain_mixed == 0, msg);
    glDeleteProgram(smooth);
    glDeleteProgram(tex1);
    aglDestroyContext(ctx);

    /* 4x MSAA. */
    if (!(ctx = context(bm, 4)))
        return 20;
    glGetIntegerv(GL_SAMPLE_BUFFERS, &sb);
    glGetIntegerv(GL_SAMPLES, &sm);
    sprintf(msg, "MSAA: GL_SAMPLE_BUFFERS %ld, GL_SAMPLES %ld (1, 4)", (long)sb, (long)sm);
    check(sb == 1 && sm == 4, msg);

    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    tri(slant, 0, 1, 1, 1);
    msaa_mixed = mixed_pixels();
    a = red(W / 2, H / 2);
    b = red(2, H - 3);
    sprintf(msg, "MSAA: the slanted edge has %d mixed pixels (some), inside %d (255), outside %d (0)",
            msaa_mixed, a, b);
    check(msaa_mixed > 50 && a == 255 && b == 0, msg);

    /* Sample coverage. */
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_SAMPLE_COVERAGE);
    glSampleCoverage(0.5f, GL_FALSE);
    full(0, 1, 1, 1);
    a = red(W / 2, H / 2);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glSampleCoverage(0.5f, GL_TRUE);
    full(0, 1, 0, 0);
    glSampleCoverage(0.5f, GL_FALSE);
    full(0, 0, 0, 1);
    b = red(W / 2, H / 2);
    {
        GLubyte p[4];
        glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        c = p[2];
    }
    glDisable(GL_SAMPLE_COVERAGE);
    sprintf(msg, "coverage 0.5: grey %d (about 128); inverted red %d and plain blue %d (about 128 each)", a, b, c);
    check(a > 100 && a < 156 && b > 100 && b < 156 && c > 100 && c < 156, msg);

    /* A mid-frame split: depth kept with all four samples. */
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    full(0.0f, 1, 0, 0);       /* red, nearer */
    a = red(W / 2, H / 2);     /* glReadPixels: the job is rendered, depth stored */
    full(0.5f, 0, 1, 0);       /* green, behind: must not show */
    tri(slant, -0.5f, 0, 0, 1); /* blue, in front, its edge antialiased */
    b = red(2, H - 3);         /* outside the blue: still red */
    c = mixed_pixels();
    glDisable(GL_DEPTH_TEST);
    sprintf(msg, "split: red %d before (255), red %d behind the green after (255), %d mixed edge pixels",
            a, b, c);
    check(a == 255 && b == 255 && c > 50, msg);

    /* Stencil across flushes, as dEQP-GLES2 multisample.stencil: a pattern
     * writes stencil 1 (read back: a flush), a colour-only clear (read back:
     * another), then a full quad with GL_EQUAL 1 must give the same picture. */
    {
        GLubyte *p1 = malloc(W * H * 4), *p2 = malloc(W * H * 4);
        int k, diff = 0, lit = 0;
        if (p1 && p2) {
            glClearColor(0, 0, 0, 1);
            glClearStencil(0);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
            glEnable(GL_STENCIL_TEST);
            glStencilFunc(GL_ALWAYS, 1, 1);
            glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
            tri(slant, 0, 1, 1, 1);
            glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, p1);
            glClear(GL_COLOR_BUFFER_BIT);
            a = red(W / 2, H / 2);
            glStencilFunc(GL_EQUAL, 1, 1);
            glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
            full(0, 1, 1, 1);
            glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, p2);
            glDisable(GL_STENCIL_TEST);
            for (k = 0; k < W * H; k++) {
                if (p1[k * 4] > 128)
                    lit++;
                if (p1[k * 4] != p2[k * 4])
                    diff++;
            }
        }
        free(p1);
        free(p2);
        sprintf(msg, "stencil across two flushes: cleared to %d (0), %d pixels lit, %d differ (0)", a, lit, diff);
        check(a == 0 && lit > 1000 && diff == 0, msg);
    }

    /* An FBO in the MSAA context: single-sampled, drawn, then sampled. */
    {
        GLuint t, f;
        static const GLfloat v[] = {-1, -1, 0, 0, 0, 1, -1, 0, 1, 0, -1, 1, 0, 0, 1, 1, 1, 0, 1, 1};
        GLint fsb = -1;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &f);
        glBindFramebuffer(GL_FRAMEBUFFER, f);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
        glGetIntegerv(GL_SAMPLE_BUFFERS, &fsb);
        glViewport(0, 0, 64, 64);
        glClearColor(0, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        tri(slant, 0, 1, 0, 1);
        a = red(32, 32);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, W, H);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(tex1);
        glBindTexture(GL_TEXTURE_2D, t);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 20, v);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 20, v + 3);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisableVertexAttribArray(1);
        b = red(W / 2, H / 2);
        sprintf(msg, "fbo: GL_SAMPLE_BUFFERS %ld there (0), its centre red %d (255), sampled on the screen %d (255)",
                (long)fsb, a, b);
        check(fsb == 0 && a == 255 && b == 255, msg);
        glDeleteFramebuffers(1, &f);
        glDeleteTextures(1, &t);
    }

    glUseProgram(0);
    glDeleteProgram(smooth);
    glDeleteProgram(tex1);
    check(glGetError() == GL_NO_ERROR, "no GL error left over");
    aglDestroyContext(ctx);

    samples_test();
    outside_test(bm);
    after = AvailMem(MEMF_ANY);
    sprintf(msg, "destroy returns the memory (%ld bytes difference)", (long)after - (long)before);
    check(after + 32768 >= before, msg);
    FreeBitMap(bm);
    OGLES2Close();
    printf("%s: %d of %d checks passed\n", failures ? "FAILED" : "ALL PASSED", checks - failures, checks);
    return failures ? 10 : 0;
}
