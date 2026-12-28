/*
 * meshfirst: what the first draw from new vertex and index buffers costs.
 * From ogles3's tests/perf (PI3_PLAN 11.3, step 0), without its vertex array
 * objects: each draw binds the mesh's buffers and gives its three pointers.
 * Meshes of three interleaved arrays (position, normal, texture coordinate:
 * 32 bytes a vertex) and 16-bit indices, GL_STATIC_DRAW, all loaded, then a
 * draw of 300 indices each, whatever the buffer's size:
 *   first   the first draw from the buffers
 *   other   the first draw with other indices of the same buffers
 *   second  the first one again
 * Ways: plain; prep (OGLES2_CCT_PISTORM_PREPARE_VERTEX_ARRAY for each after
 * the load: its time under "prep"); short (plain, the arrays of 3, 3 and 2
 * GL_SHORT); frag (plain, with FRAG small blocks in the system's free list).
 *   usage: meshfirst [ROUNDS=3] [FRAG=20000] [WAY=plain]
 * The two largest sizes are a game port's shared buffers (1.4 and 3 MB,
 * 128 KB of indices; the first mesh drawn from one pays for all of it).
 * A line per size and way, microseconds a mesh:
 *   MESH <way> <vertices> load <us> prep <us> first <us> other <us> second <us>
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

#define W 128
#define H 128
#define MAXN 16
#define MAXV 85857
#define MAXI 63870 /* indices; as many as the port has with 42774 vertices */
#define DRAWN 300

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

static const char *vs_src = "attribute vec3 a_pos; attribute vec3 a_nrm; attribute vec2 a_tc; varying vec4 v_c;\n"
                            "void main() { v_c = vec4(a_nrm.xy, a_tc); gl_Position = vec4(a_pos, 1.0); }\n";
static const char *fs_src = "precision mediump float; varying vec4 v_c;\n"
                            "void main() { gl_FragColor = v_c; }\n";

static const char *ways[] = {"plain", "prep", "short", "frag"};
enum { W_PLAIN, W_PREP, W_SHORT, W_FRAG };
static float *verts;
static UWORD *idx;

/* mesh k's buffers and pointers */
static void bind(const GLuint *buf, int k, int way)
{
    GLenum ty = way == W_SHORT ? GL_SHORT : GL_FLOAT;
    glBindBuffer(GL_ARRAY_BUFFER, buf[2 * k]);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buf[2 * k + 1]);
    glVertexAttribPointer(0, 3, ty, way == W_SHORT, 32, (const void *)0);
    glVertexAttribPointer(1, 3, ty, way == W_SHORT, 32, (const void *)12);
    glVertexAttribPointer(2, 2, ty, way == W_SHORT, 32, (const void *)24);
}

static void run(int way, int nv, int rounds)
{
    GLuint buf[2 * MAXN];
    double load = 0, prep = 0, first = 0, other = 0, second = 0, t0;
    int n = nv > 16000 ? 2 : nv > 4000 ? 4 : nv > 1000 ? 8 : MAXN, ni = (nv - 2) * 3 > MAXI ? MAXI : (nv - 2) * 3, r, i, k;
    GLenum err;
    for (r = 0; r < rounds; r++) {
        glGenBuffers(2 * n, buf);
        t0 = now_us();
        for (i = 0; i < n; i++) {
            glBindBuffer(GL_ARRAY_BUFFER, buf[2 * i]);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buf[2 * i + 1]);
            glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)nv * 32, verts, GL_STATIC_DRAW);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)ni * 2, idx, GL_STATIC_DRAW);
        }
        load += now_us() - t0;
        if (way == W_PREP) {
            t0 = now_us();
            for (i = 0; i < n; i++) {
                bind(buf, i, way);
                aglSetParamsTags2(OGLES2_CCT_PISTORM_PREPARE_VERTEX_ARRAY, GL_UNSIGNED_SHORT, TAG_DONE);
            }
            prep += now_us() - t0;
        }
        for (k = 0; k < 3; k++) {
            glFinish();
            glDrawArrays(GL_TRIANGLES, 0, 0);
            t0 = now_us();
            for (i = 0; i < n; i++) {
                bind(buf, i, way);
                glDrawElements(GL_TRIANGLES, DRAWN, GL_UNSIGNED_SHORT, (const void *)((ULONG)(k == 1 ? ni - DRAWN : 0) * 2));
            }
            *(k == 0 ? &first : k == 1 ? &other : &second) += now_us() - t0;
        }
        glFinish();
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glDeleteBuffers(2 * n, buf);
    }
    n *= rounds;
    printf("MESH %-5s %5d load %5ld prep %5ld first %5ld other %4ld second %4ld\n", ways[way], nv,
           (long)(load / n), (long)(prep / n), (long)(first / n), (long)(other / n), (long)(second / n));
    if ((err = glGetError()) != GL_NO_ERROR)
        printf("GL error 0x%04lx\n", (unsigned long)err);
    fflush(stdout);
}

/* texfirst.c's: n small blocks taken, every second one given back. */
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
    static const int sizes[] = {128, 1000, 4000, 16000, 42774, MAXV};
    const char *only = 0;
    struct BitMap *bm = 0;
    void *ctx = 0;
    ULONG err = 0;
    int rounds = 3, i, w, k, rc = 20;
    long nf = 20000;
    GLuint p, v, s;
    GLint ok = 0;
    for (i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "ROUNDS=", 7))
            rounds = atoi(argv[i] + 7);
        else if (!strncmp(argv[i], "FRAG=", 5))
            nf = atol(argv[i] + 5);
        else if (!strncmp(argv[i], "WAY=", 4))
            only = argv[i] + 4;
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
    verts = AllocVec(MAXV * 32, MEMF_ANY);
    idx = AllocVec(MAXI * sizeof(UWORD), MEMF_ANY);
    if (!bm || !verts || !idx || !OGLES2Open()) {
        printf("needs a 32-bit bitmap, 3 MB and ogles2.library\n");
        goto out;
    }
    for (i = 0; i < MAXV; i++) {
        verts[i * 8] = (float)(i & 15) * 0.01f;
        verts[i * 8 + 1] = (float)((i >> 4) & 15) * 0.01f;
        verts[i * 8 + 2] = 0.0f;
        for (k = 3; k < 8; k++)
            verts[i * 8 + k] = (float)((i * k) & 255) / 255.0f;
    }
    for (i = 0; i < MAXI; i++)
        idx[i] = (UWORD)(i / 3 + i % 3);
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
    glBindAttribLocation(p, 1, "a_nrm");
    glBindAttribLocation(p, 2, "a_tc");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        printf("the program does not link\n");
        goto out;
    }
    glUseProgram(p);
    printf("meshfirst %s, %d rounds, us a mesh; %s", (const char *)glGetString(GL_VERSION), rounds,
           (const char *)OGLES2Base->lib_IdString);
    for (i = 0; i < 3; i++)
        glEnableVertexAttribArray((GLuint)i);
    run(W_PLAIN, 128, 1); /* the program's own first draw: not counted */
    printf("(the line above: a warm-up)\n");
    for (w = 0; w < 4; w++) {
        if (only && strcmp(only, ways[w]))
            continue;
        if (w == W_FRAG)
            fragment(nf);
        for (k = 0; k < 6; k++)
            run(w, sizes[k], rounds);
    }
    printf("DONE\n");
    rc = 0;
out:
    unfragment();
    if (ctx)
        aglDestroyContext(ctx);
    if (OGLES2Base)
        OGLES2Close();
    if (idx)
        FreeVec(idx);
    if (verts)
        FreeVec(verts);
    if (bm)
        FreeBitMap(bm);
    if (GfxBase)
        CloseLibrary((struct Library *)GfxBase);
    CloseDevice((struct IORequest *)&tr);
    return rc;
}
