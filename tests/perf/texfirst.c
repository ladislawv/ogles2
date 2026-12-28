/*
 * texfirst: what the first draw with a new texture costs (a game port's
 * request to ogles3, 2026-12-22: 0.76 ms a draw, about 2 ms for a large one). Textures
 * with whole mip chains, given and drawn as a game does: all of them loaded,
 * the GPU idle, then a draw each; a second draw each to compare. Four ways:
 *   plain  the levels
 *   sub    and level 0's first 4x4 texels given again (glTexSubImage2D /
 *          glCompressedTexSubImage2D: the library then makes the GPU copy)
 *   prep   and OGLES2_CCT_PISTORM_PREPARE_TEXTURE for each (its time under "sub")
 *   frag   plain, with FRAG small blocks in the system's free list
 *   usage: texfirst [ROUNDS=3] [FRAG=20000]
 * From ogles3's tests/perf (PI3_PLAN 11.3, step 0).
 * A line per format, size and way, microseconds a texture:
 *   TEX <way> <format> <size> load <us> sub <us> first <us> second <us>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <exec/types.h>
#include <exec/memory.h>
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

#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif

#define W 128
#define H 128
#define MAXN 16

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

static const char *vs_src = "attribute vec2 a_pos; varying vec2 v_tc;\n"
                            "void main() { v_tc = a_pos * 4.0; gl_Position = vec4(a_pos, 0.0, 1.0); }\n";
static const char *fs_src = "precision mediump float; uniform sampler2D u_tex; varying vec2 v_tc;\n"
                            "void main() { gl_FragColor = texture2D(u_tex, v_tc); }\n";

static const struct {
    const char *name;
    GLenum fmt; /* 0: RGBA8 */
    int block;  /* bytes a 4x4 block, or a texel */
    int nosub;  /* ETC1: no sub-images (OES_compressed_ETC1_RGB8_texture) */
} fmts[] = {{"BC1", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 8, 0}, {"BC3", GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 16, 0}, {"RGBA8", 0, 4, 0},
             {"ETC1", GL_ETC1_RGB8_OES, 8, 1}};

static const char *ways[] = {"plain", "sub", "prep", "frag"};
static UBYTE *texels;

static long level_bytes(int f, int s)
{
    return fmts[f].fmt ? (long)((s + 3) / 4) * ((s + 3) / 4) * fmts[f].block : (long)s * s * 4;
}

static void run(int way, int f, int size, int rounds)
{
    GLuint tex[MAXN];
    double load = 0, sub = 0, first = 0, second = 0, t0;
    int n = size > 512 ? 4 : size > 256 ? 8 : MAXN, r, i, l, s;
    GLenum err;
    if (way == 1 && fmts[f].nosub)
        return;
    for (r = 0; r < rounds; r++) {
        glGenTextures(n, tex);
        t0 = now_us();
        for (i = 0; i < n; i++) {
            glBindTexture(GL_TEXTURE_2D, tex[i]);
            for (l = 0, s = size; s; l++, s >>= 1)
                if (fmts[f].fmt)
                    glCompressedTexImage2D(GL_TEXTURE_2D, l, fmts[f].fmt, s, s, 0, level_bytes(f, s), texels + i * 64);
                else
                    glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, s, s, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels + i * 64);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        }
        load += now_us() - t0;
        if (way == 1 || way == 2) {
            t0 = now_us();
            for (i = 0; i < n; i++) {
                if (way == 2) {
                    aglSetParamsTags2(OGLES2_CCT_PISTORM_PREPARE_TEXTURE, (ULONG)tex[i], TAG_DONE);
                    continue;
                }
                glBindTexture(GL_TEXTURE_2D, tex[i]);
                if (fmts[f].fmt)
                    glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, fmts[f].fmt, fmts[f].block, texels + i * 64);
                else
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texels + i * 64);
            }
            sub += now_us() - t0;
        }
        glFinish();
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); /* the job begun: not in the first draw's time */
        t0 = now_us();
        for (i = 0; i < n; i++) {
            glBindTexture(GL_TEXTURE_2D, tex[i]);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        first += now_us() - t0;
        glFinish();
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        t0 = now_us();
        for (i = 0; i < n; i++) {
            glBindTexture(GL_TEXTURE_2D, tex[i]);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        second += now_us() - t0;
        glFinish();
        glBindTexture(GL_TEXTURE_2D, 0);
        glDeleteTextures(n, tex);
    }
    n *= rounds;
    printf("TEX %-5s %-5s %4d load %6ld sub %6ld first %6ld second %4ld\n", ways[way], fmts[f].name, size,
           (long)(load / n), (long)(sub / n), (long)(first / n), (long)(second / n));
    if ((err = glGetError()) != GL_NO_ERROR)
        printf("GL error 0x%04lx\n", (unsigned long)err);
    fflush(stdout);
}

/* n small blocks taken and every second one given back: a free list of
 * about n / 2 pieces, as a program that ran for a while leaves it. */
static APTR *frag;
static long nfrag;
static void fragment(long n)
{
    long i;
    if (!(frag = AllocVec((ULONG)n * sizeof(*frag), MEMF_ANY | MEMF_CLEAR)))
        return;
    nfrag = n;
    for (i = 0; i < n; i++)
        frag[i] = AllocVec(48 + (i * 40) % 256, MEMF_FAST | MEMF_REVERSE);
    for (i = 0; i < n; i += 2) {
        FreeVec(frag[i]);
        frag[i] = 0;
    }
}

static void unfragment(void)
{
    long i;
    if (!frag)
        return;
    for (i = 0; i < nfrag; i++)
        if (frag[i])
            FreeVec(frag[i]);
    FreeVec(frag);
}

int main(int argc, char **argv)
{
    static const int sizes[] = {128, 256, 512, 1024};
    static const float quad[] = {-0.05f, -0.05f, 0.05f, -0.05f, -0.05f, 0.05f, 0.05f, 0.05f};
    struct BitMap *bm = 0;
    void *ctx = 0;
    ULONG err = 0;
    int rounds = 3, i, w, f, k, rc = 20;
    long nf = 20000;
    GLuint p, v, s, vbo;
    GLint ok = 0;
    for (i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "ROUNDS=", 7))
            rounds = atoi(argv[i] + 7);
        else if (!strncmp(argv[i], "FRAG=", 5))
            nf = atol(argv[i] + 5);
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
    texels = AllocVec(1024 * 1024 * 4 + MAXN * 64, MEMF_ANY);
    if (!bm || !texels || !OGLES2Open()) {
        printf("needs a 32-bit bitmap, 4 MB and ogles2.library\n");
        goto out;
    }
    for (i = 0; i < (1024 * 1024 * 4 + MAXN * 64) / 4; i++)
        ((ULONG *)texels)[i] = (ULONG)i * 0x9E3779B1UL;
    ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, OGLES2_CCT_DEPTH, 0, OGLES2_CCT_VSYNC, FALSE,
                                TAG_DONE);
    if (!ctx) {
        printf("aglCreateContext2 failed (%lu)\n", (unsigned long)err);
        goto out;
    }
    aglMakeCurrent(ctx);
    v = glCreateShader(GL_VERTEX_SHADER);
    s = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vs_src, 0);
    glShaderSource(s, 1, &fs_src, 0);
    glCompileShader(v);
    glCompileShader(s);
    p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, s);
    glBindAttribLocation(p, 0, "a_pos");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        printf("the program does not link\n");
        goto out;
    }
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "u_tex"), 0);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glEnableVertexAttribArray(0);
    printf("texfirst %s, %d rounds, us a texture; %s", (const char *)glGetString(GL_VERSION), rounds,
           (const char *)OGLES2Base->lib_IdString);
    for (w = 0; w < 4; w++) {
        if (w == 3) {
            double t0 = now_us();
            fragment(nf);
            printf("free list: %ld blocks taken, half given back, %ld ms\n", nf, (long)((now_us() - t0) / 1000));
        }
        for (f = 0; f < 4; f++)
            for (k = 0; k < 4; k++)
                run(w, f, sizes[k], rounds);
    }
    printf("DONE\n");
    rc = 0;
out:
    unfragment();
    if (ctx)
        aglDestroyContext(ctx);
    if (OGLES2Base)
        OGLES2Close();
    if (texels)
        FreeVec(texels);
    if (bm)
        FreeBitMap(bm);
    if (GfxBase)
        CloseLibrary((struct Library *)GfxBase);
    CloseDevice((struct IORequest *)&tr);
    return rc;
}
