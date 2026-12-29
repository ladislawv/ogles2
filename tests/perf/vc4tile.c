/*
 * vc4tile: the Pi 3's texture storage by itself, on any machine: the library's
 * ogles2/vc4/texture_vc4.c (built into this program, with vc4core/tiling.c and
 * its other loops, over plain memory and without a GPU) against a texel at a
 * time: uploads of every stored format, boxes at random into them and back,
 * S3TC, ETC1, a half-float texture's planes and the image a job draws into; T and LT
 * levels, sizes on and off the utiles' bounds, one face and six. Then the times
 * of a few uploads and reads. Needs no GL and opens no library; the CPU's side
 * only: whether the GPU reads what lies there is for the card (docs/PI3_PLAN.md
 * 11.4). Nothing to see. Package m10-2.   usage: vc4tile
 * Lines: PASS / FAIL, then  TILE <what> <microseconds>
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <devices/timer.h>
#include <proto/timer.h>
#include "../../ogles2/vc4/texture_vc4.c"
#ifdef OLD_TREE /* built with the texture_vc4.c of before, for its times */
#define block_bytes dxt_block_bytes
static BOOL ogles2_tex_decode_etc1;
#else
BOOL ogles2_tex_decode_etc1;
#endif

struct Device *TimerBase;
static struct timerequest tr;
static ULONG efreq;

/* ---- what texture_vc4.c takes from the library ---- */

static int mem_alloc(struct v3d_mem *m, ULONG size, BOOL clear)
{
    UBYTE *p = AllocVec(size + 4096 + 4, MEMF_FAST | (clear ? MEMF_CLEAR : 0));
    memset(m, 0, sizeof(*m));
    if (!p)
        return -1;
    m->hostptr = (void *)(((ULONG)p + 4 + 4095) & ~4095UL);
    ((ULONG *)m->hostptr)[-1] = (ULONG)p;
    m->busaddr = (ULONG)m->hostptr;
    m->size = size;
    return 0;
}
static void mem_free(struct v3d_mem *m)
{
    FreeVec((APTR)((ULONG *)m->hostptr)[-1]);
    m->size = 0;
}
static const struct OGLES2Backend backend = {.mem_alloc = mem_alloc, .mem_free = mem_free};
const struct OGLES2Backend *ogles2_backend = &backend;

void ogles2_log(const char *fmt, ...) {}
void vc4_os_invalidate(const void *p, uint32_t n) {}
BOOL ogles2_texture_renderable(const struct OGLES2Texture *t, int k, int l) { return TRUE; }
BOOL ogles2_texture_upload(struct OGLES2Texture *t) { return FALSE; }
const struct vc4_tex_format *ogles2_vc4_storage(const struct OGLES2Texture *t)
{
    if (t->f[0].format[0] == GL_ETC1_RGB8_OES)
        return ogles2_tex_decode_etc1 ? vc4_tex_format(GL_RGB, GL_UNSIGNED_BYTE) : vc4_tex_format(GL_ETC1_RGB8_OES, 0);
    if (block_bytes(t->f[0].format[0]))
        return vc4_tex_format(GL_RGBA, GL_UNSIGNED_BYTE);
    return vc4_tex_format(t->f[0].format[0], t->f[0].type[0]);
}
/* What only the parts with a GPU call: not reached */
void never(void)
{
    printf("FAIL: a function that needs the GPU was called\n");
    exit(20);
}
#define NEVER(name) __asm__(".text\n\t.even\n\t.globl _" #name "\n_" #name ":\n\tjmp _never\n");
NEVER(vc4_os_gpu_reachable)
NEVER(ogles2_vc4_mem_free_after)
NEVER(ogles2_vc4_bus)
NEVER(ogles2_copy_levels)
NEVER(vc4_mem_alloc)
NEVER(vc4_mem_free)
NEVER(vc4_job_init)
NEVER(vc4_job_begin)
NEVER(vc4_job_end_lists)
NEVER(vc4_job_bin)
NEVER(vc4_job_render_start)
NEVER(vc4_job_render_wait)
NEVER(v3d_gpu_lock)
NEVER(v3d_gpu_unlock)
NEVER(ogles2_job_idle_gpu)
NEVER(ogles2_job_finish)
NEVER(ogles2_device_reset)
NEVER(ogles2_device_gpu_lock)
NEVER(ogles2_texture_depth)
NEVER(ogles2_texture_ts)
NEVER(ogles2_texture_complete)
NEVER(ogles2_texture_fallback)
NEVER(ogles2_texture_as_rgba8)
NEVER(ogles2_vc4_sampler_emu)
BOOL ogles2_tex_cpu_uploads;

/* ---- random texels ---- */

static ULONG seed = 0x2f6e2b1;
static ULONG rnd(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static BOOL negatives; /* some of the floats below 0 */
static void fill(ULONG *d, ULONG longs, int cls)
{
    for (; longs; longs--) {
        ULONG v = rnd();
        if (cls == CLASS_FLOAT) /* up to 8, a few zeros */
            v = v & 0x70000 ? (0x38000000UL + (v & 0x08ffffff)) | (negatives && !(v & 0x7000000) ? v & 0x80000000UL : 0)
                            : (negatives ? v & 0x80000000UL : 0);
        *d++ = v;
    }
}

/* ---- a texel at a time ---- */

/* The stored texel's place: face k's, level l's, texel (x, y) */
static UBYTE *place(UBYTE *mem, const struct vc4_texture_layout *t, int k, int l, int x, int y)
{
    return mem + (ULONG)k * t->face_stride + t->level[l].offset +
           vc4_texel_offset(&t->level[l], t->cpp, (ULONG)x, (ULONG)y);
}

/* What the GPU's copy (and the negative values' planes) must hold */
static UBYTE *want, *want_neg;
static BOOL have_neg;

static void ref_store(const struct vc4_tex *g, int cls, int k, int l, const UBYTE *src, ULONG stride, int x, int y,
                      int w, int h)
{
    int i, j;
    ULONG p, n = copy_bytes(cls);
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++) {
            const UBYTE *s = src + (ULONG)j * stride + (ULONG)i * n;
            if (cls != CLASS_FLOAT) {
                UBYTE v[4];
                pack(g->f, cls, s, v, 1);
                memcpy(place(want, &g->lay, k, l, x + i, y + j), v, g->lay.cpp);
                continue;
            }
            for (p = 0; p < 4; p++) {
                ULONG f = ((const ULONG *)s)[p];
                UWORD v = ogles2_float_to_half(u2f(f & 0x7fffffff)), pos = v, neg = 0;
                if (f & 0x80000000UL && f << 1) {
                    neg = v;
                    pos = 0;
                    have_neg = TRUE;
                }
                pos = f << 1 ? pos : (UWORD)(f >> 16); /* -0 stays */
                *(UWORD *)(place(want, &g->lay, k, l, x + i, y + j) + p * g->plane_stride) = vc4_le16(pos);
                *(UWORD *)(place(want_neg, &g->lay, k, l, x + i, y + j) + p * g->plane_stride) = vc4_le16(neg);
            }
        }
}

static void ref_blocks(const struct vc4_tex *g, GLenum format, int k, int l, const UBYTE *src, int x, int y, int w,
                       int h)
{
    int type = format == GL_COMPRESSED_RGB_S3TC_DXT1_EXT    ? VC4_S3TC_DXT1_RGB
             : format == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT   ? VC4_S3TC_DXT1_RGBA
             : format == GL_COMPRESSED_RGBA_S3TC_DXT3_EXT   ? VC4_S3TC_DXT3 : VC4_S3TC_DXT5;
    int i, j;
    ULONG bb = block_bytes(format), bw = blocks4((ULONG)w);
    if (g->f->block) { /* ETC1: the blocks as they are, an image of them */
        for (j = 0; j < (h + 3) / 4; j++)
            for (i = 0; i < (int)bw; i++)
                memcpy(place(want, &g->lay, k, l, x / 4 + i, y / 4 + j), src + ((ULONG)j * bw + (ULONG)i) * bb, bb);
        return;
    }
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++) {
            UBYTE t[16][4];
            if (format == GL_ETC1_RGB8_OES) /* probe E */
                ogles2_etc1_decode(src + ((ULONG)(j / 4) * bw + (ULONG)(i / 4)) * bb, 4, 4, t[0]);
            else
#ifdef OLD_TREE
            vc4_s3tc_block(src + ((ULONG)(j / 4) * bw + (ULONG)(i / 4)) * bb, type, t);
#else
            vc4_s3tc_block(src + ((ULONG)(j / 4) * bw + (ULONG)(i / 4)) * bb, type, t[0], 16);
#endif
            memcpy(place(want, &g->lay, k, l, x + i, y + j), t[(j & 3) * 4 + (i & 3)], 4);
        }
}

/* The load before 2026-12-28 */
static void ref_unpack1(const struct vc4_tex_format *f, int cls, const UBYTE *p, UBYTE *d)
{
    ULONG v = (ULONG)p[0] | (ULONG)p[1] << 8;
    if (cls == CLASS_DEPTH24 || cls == CLASS_DEPTH16) {
        ULONG w = v | (ULONG)p[2] << 16 | (ULONG)p[3] << 24;
        *(ULONG *)d = cls == CLASS_DEPTH16 ? w >> 16 : w;
        return;
    }
    switch (f->hw_type) {
    case VC4_TEX_RGB565:
        d[0] = (UBYTE)((v >> 8 & 0xf8) | v >> 13);
        d[1] = (UBYTE)((v >> 3 & 0xfc) | (v >> 9 & 3));
        d[2] = (UBYTE)((v << 3 & 0xf8) | (v >> 2 & 7));
        d[3] = 255;
        break;
    case VC4_TEX_RGBA4444:
        d[0] = (UBYTE)((v >> 12) * 17);
        d[1] = (UBYTE)((v >> 8 & 15) * 17);
        d[2] = (UBYTE)((v >> 4 & 15) * 17);
        d[3] = (UBYTE)((v & 15) * 17);
        break;
    case VC4_TEX_RGBA5551:
        d[0] = (UBYTE)((v >> 8 & 0xf8) | v >> 13);
        d[1] = (UBYTE)((v >> 3 & 0xf8) | (v >> 8 & 7));
        d[2] = (UBYTE)((v << 2 & 0xf8) | (v >> 3 & 7));
        d[3] = (UBYTE)(v & 1 ? 255 : 0);
        break;
    case VC4_TEX_ALPHA:
        if (f->key_format == VC4K_A8_UNORM) {
            d[0] = d[1] = d[2] = 0;
            d[3] = p[0];
        } else {
            d[0] = d[1] = d[2] = p[0];
            d[3] = 255;
        }
        break;
    case VC4_TEX_LUMALPHA:
        d[0] = d[1] = d[2] = p[0];
        d[3] = p[1];
        break;
    default:
        d[0] = p[0];
        d[1] = p[1];
        d[2] = p[2];
        d[3] = f->hw_type == VC4_TEX_RGBX8888 ? 255 : p[3];
        break;
    }
}

/* ---- a case ---- */

static ULONG checks, wrong;
static struct OGLES2Texture tx;
static char what[80];
static ULONG *ram, *ram2;
#define RAM_LONGS (200UL * 200 * 4)

static void differs(const char *step, ULONG at)
{
    if (wrong++ < 40)
        printf("%s: %s wrong at byte %lu\n", what, step, (unsigned long)at);
}

static void same(const char *step, const void *a, const void *b, ULONG n)
{
    const UBYTE *p = a, *q = b;
    ULONG i;
    checks++;
    if (memcmp(p, q, n)) {
        for (i = 0; p[i] == q[i]; i++)
            ;
        differs(step, i);
    }
}

static void compare(const char *step)
{
    const struct vc4_tex *g = VT(&tx);
    same(step, g->mem.hostptr, want, g->mem.size);
    checks++;
    if ((g->neg.size != 0) != (have_neg != 0))
        differs(step, g->neg.size); /* planes for negative values without one, or none with one */
    else if (g->neg.size)
        same(step, g->neg.hostptr, want_neg, 4 * g->plane_stride);
}

static void unmake(void)
{
    int k, l;
    ogles2_vc4_tex_free(&tx);
    for (k = 0; k < 6; k++)
        for (l = 0; l < MAX_LEVELS; l++)
            if (tx.f[k].shadow[l])
                FreeVec(tx.f[k].shadow[l]);
    if (want)
        FreeVec(want);
    if (want_neg)
        FreeVec(want_neg);
    want = want_neg = 0;
    have_neg = FALSE;
}

/* The texture with random RAM copies, stored as the library's first use does */
static BOOL make(GLenum format, GLenum type, int w, int h, int levels, BOOL cube)
{
    int k, l;
    memset(&tx, 0, sizeof(tx));
    tx.target = cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
    for (k = 0; k < faces(&tx); k++)
        for (l = 0; l < levels; l++) {
            struct OGLES2Face *f = &tx.f[k];
            ULONG bb = block_bytes(format), n;
            f->w[l] = (UWORD)(w >> l ? w >> l : 1);
            f->h[l] = (UWORD)(h >> l ? h >> l : 1);
            f->defined |= 1UL << l;
            f->format[l] = format;
            f->type[l] = type;
            n = bb ? blocks4(f->w[l]) * blocks4(f->h[l]) * bb
                   : (ULONG)f->w[l] * f->h[l] * copy_bytes(level_class(f, l));
            if (!(f->shadow[l] = AllocVec(n, MEMF_ANY)))
                return FALSE;
            fill((ULONG *)f->shadow[l], n / 4, level_class(f, l));
        }
    return ogles2_vc4_tex_upload(&tx) && VT(&tx);
}

static void one(GLenum format, GLenum type, int w, int h, int levels, BOOL cube, const char *name)
{
    struct vc4_tex *g;
    int k, l, n, cls;
    ULONG bb = block_bytes(format), i;
    sprintf(what, "%s %dx%d, %d levels%s%s", name, w, h, levels, cube ? ", cube" : "", negatives ? ", negative" : "");
    if (!make(format, type, w, h, levels, cube)) {
        printf("%s: no memory\n", what);
        wrong++;
        unmake();
        return;
    }
    g = VT(&tx);
    cls = g->cls;
    if (!(want = AllocVec(g->mem.size, MEMF_ANY | MEMF_CLEAR)) ||
        (g->plane_stride && !(want_neg = AllocVec(4 * g->plane_stride, MEMF_ANY | MEMF_CLEAR)))) {
        printf("%s: no memory\n", what);
        wrong++;
        unmake();
        return;
    }
    for (k = 0; k < faces(&tx); k++)
        for (l = 0; l < levels; l++) {
            struct OGLES2Face *f = &tx.f[k];
            if (bb)
                ref_blocks(g, format, k, l, f->shadow[l], 0, 0, f->w[l], f->h[l]);
            else
                ref_store(g, cls, k, l, f->shadow[l], (ULONG)f->w[l] * copy_bytes(cls), 0, 0, f->w[l], f->h[l]);
        }
    compare("the upload");
    for (n = 0; n < 12; n++) { /* boxes into it */
        int x, y, bw, bh, lw, lh;
        ULONG stride;
        k = (int)(rnd() % (ULONG)faces(&tx));
        l = n & 1 ? 0 : (int)(rnd() % (ULONG)levels);
        lw = tx.f[k].w[l];
        lh = tx.f[k].h[l];
        x = (int)(rnd() % (ULONG)lw);
        y = (int)(rnd() % (ULONG)lh);
        if (bb) {
            x &= ~3;
            y &= ~3;
        }
        bw = 1 + (int)(rnd() % (ULONG)(lw - x));
        bh = 1 + (int)(rnd() % (ULONG)(lh - y));
        if (bb) { /* up to a block's bound or the edge */
            bw = x + ((bw + 3) & ~3) > lw ? lw - x : (bw + 3) & ~3;
            bh = y + ((bh + 3) & ~3) > lh ? lh - y : (bh + 3) & ~3;
        }
        fill(ram, RAM_LONGS, cls);
        stride = ((ULONG)bw + (n & 2 ? 3 : 0)) * copy_bytes(cls);
        ogles2_vc4_tex_store(&tx, k, l, (UBYTE *)ram, stride, x, y, bw, bh);
        if (bb)
            ref_blocks(g, format, k, l, (UBYTE *)ram, x, y, bw, bh);
        else
            ref_store(g, cls, k, l, (UBYTE *)ram, stride, x, y, bw, bh);
        if (n % 3 == 2)
            compare("a box");
    }
    for (n = 0; n < (cls == CLASS_FLOAT || g->f->block ? 0 : 8); n++) { /* and back */
        int x, y, bw, bh, a, b;
        ULONG stride;
        k = (int)(rnd() % (ULONG)faces(&tx));
        l = n & 1 ? 0 : (int)(rnd() % (ULONG)levels);
        x = (int)(rnd() % tx.f[k].w[l]);
        y = (int)(rnd() % tx.f[k].h[l]);
        bw = 1 + (int)(rnd() % (ULONG)(tx.f[k].w[l] - x));
        bh = 1 + (int)(rnd() % (ULONG)(tx.f[k].h[l] - y));
        stride = ((ULONG)bw + (n & 2 ? 3 : 0)) * 4;
        memset(ram, 0x5a, stride * (ULONG)bh);
        memset(ram2, 0x5a, stride * (ULONG)bh);
        if (!ogles2_vc4_tex_load(&tx, k, l, x, y, bw, bh, (UBYTE *)ram, stride))
            differs("a load refused", 0);
        for (b = 0; b < bh; b++)
            for (a = 0; a < bw; a++)
                ref_unpack1(g->f, cls, place(want, &g->lay, k, l, x + a, y + b),
                            (UBYTE *)ram2 + (ULONG)b * stride + (ULONG)a * 4);
        same("a load", ram, ram2, stride * (ULONG)bh);
    }
    for (k = 0; cls == CLASS_FLOAT && k < faces(&tx); k++)
        for (l = 0; l < levels; l++) { /* the image a job draws into: made, drawn, back into the planes */
            struct OGLES2Surface s;
            const struct vc4_level *lv;
            const struct vc4_level *pl = &g->lay.level[l];
            int a, b, c, minus = n = (int)(rnd() & 1);
            UBYTE *img;
            memset(&s, 0, sizeof(s));
            if (!ogles2_vc4_tex_surface(0, &tx, k, l, &s) || !s.ub) {
                differs("no image", 0);
                break;
            }
            lv = &g->rt_lay.level[l];
            img = (UBYTE *)g->rt.hostptr;
            checks++;
            for (b = 0; b < (int)pl->height; b++)
                for (a = 0; a < (int)pl->width; a++) {
                    const UWORD *t = (const UWORD *)place(img, &g->rt_lay, k, l, a, b);
                    for (c = 0; c < 4; c++) {
                        UWORD v = *(UWORD *)(place(want, &g->lay, k, l, a, b) + (ULONG)c * g->plane_stride);
                        UWORD m = *(UWORD *)(place(want_neg, &g->lay, k, l, a, b) + (ULONG)c * g->plane_stride);
                        if (t[c] != (m ? m | 0x80 : v)) {
                            differs("the image from the planes", (ULONG)(b * (int)pl->width + a));
                            a = b = 10000;
                            break;
                        }
                    }
                }
            /* drawn: every byte, the texels outside the level negative, which must not count */
            for (i = 0; i < lv->stride * lv->padded_height / 4; i++)
                ((ULONG *)(img + (ULONG)k * g->rt_lay.face_stride + lv->offset))[i] = rnd() | 0x00800080UL;
            for (b = 0; b < (int)pl->height; b++)
                for (a = 0; a < (int)pl->width; a++) {
                    UWORD *t = (UWORD *)place(img, &g->rt_lay, k, l, a, b);
                    for (c = 0; c < 4; c++) {
                        ULONG r = rnd();
                        UWORD v, m;
                        t[c] = (UWORD)(r & 0xff7b); /* no NaN, no infinity */
                        if (!(r & 0x70000))
                            t[c] = 0;
                        if (minus && !(r & 0x380000))
                            t[c] |= 0x80; /* and some -0 */
                        m = (t[c] & 0x80) && (t[c] & 0xff7f) ? t[c] & 0xff7f : 0;
                        v = m ? 0 : t[c];
                        *(UWORD *)(place(want, &g->lay, k, l, a, b) + (ULONG)c * g->plane_stride) = v;
                        *(UWORD *)(place(want_neg, &g->lay, k, l, a, b) + (ULONG)c * g->plane_stride) = m;
                        if (m)
                            have_neg = TRUE;
                    }
                }
            for (n = 0; n < 4; n++) {
                int x = (int)(rnd() % tx.f[k].w[l]), y = (int)(rnd() % tx.f[k].h[l]);
                int bw = 1 + (int)(rnd() % (ULONG)(tx.f[k].w[l] - x)), bh = 1 + (int)(rnd() % (ULONG)(tx.f[k].h[l] - y));
                ULONG stride = ((ULONG)bw + (n & 2 ? 3 : 0)) * 16;
                memset(ram, 0x5a, stride * (ULONG)bh);
                memset(ram2, 0x5a, stride * (ULONG)bh);
                if (!ogles2_vc4_tex_load(&tx, k, l, x, y, bw, bh, (UBYTE *)ram, stride))
                    differs("a load of a drawn level refused", 0);
                for (b = 0; b < bh; b++)
                    for (a = 0; a < bw * 4; a++)
                        ram2[(ULONG)b * stride / 4 + (ULONG)a] = f2u(half_to_float(
                            vc4_le16(((UWORD *)place(img, &g->rt_lay, k, l, x + a / 4, y + b))[a & 3])));
                same("a load of a drawn level", ram, ram2, stride * (ULONG)bh);
            }
            if (rnd() & 1) { /* by itself, or several levels at the end */
                rt_split_stale(g);
                compare("the planes from the image");
            }
        }
    if (cls == CLASS_FLOAT) {
        rt_split_stale(g);
        compare("the planes from the images");
    }
    unmake();
}

/* ---- times ---- */

static ULONG now(void)
{
    struct EClockVal e;
    efreq = ReadEClock(&e);
    return e.ev_lo;
}

#define TIME(name, code) \
    do { \
        ULONG t0 = now(), t, reps = 0; \
        do { \
            code; \
            reps++; \
            t = now() - t0; \
        } while (t < efreq / 5); \
        printf("TILE %-38s %6lu.%lu\n", name, (unsigned long)((ULONG)((unsigned long long)t * 1000000 / efreq / reps)), \
               (unsigned long)((ULONG)((unsigned long long)t * 10000000 / efreq / reps) % 10)); \
    } while (0)

static void time_store(const char *name, GLenum format, GLenum type, int w, int h)
{
    char line[80];
    if (make(format, type, w, h, 1, FALSE)) {
        ULONG cb = block_bytes(format) ? 0 : copy_bytes(VT(&tx)->cls);
        sprintf(line, "store %s %dx%d", name, w, h);
        TIME(line, ogles2_vc4_tex_store(&tx, 0, 0, tx.f[0].shadow[0], (ULONG)w * cb, 0, 0, w, h));
        if (!block_bytes(format)) {
            sprintf(line, "store %s 61x61 box", name);
            TIME(line, ogles2_vc4_tex_store(&tx, 0, 0, tx.f[0].shadow[0], (ULONG)w * cb, 5, 3, 61, 61));
        }
    }
    unmake();
}

static void time_load(const char *name, GLenum format, GLenum type)
{
    char line[80];
    UBYTE *d = AllocVec(640UL * 480 * 16, MEMF_ANY);
    if (d && make(format, type, 640, 480, 1, FALSE)) {
        struct OGLES2Surface s;
        ULONG cb = copy_bytes(VT(&tx)->cls);
        if (cb == 16) {
            struct vc4_tex *g = VT(&tx);
            ogles2_vc4_tex_surface(0, &tx, 0, 0, &s);
            sprintf(line, "image from the planes, %s 640x480", name);
            TIME(line, (g->rt_fresh[0] = 0, ogles2_vc4_tex_surface(0, &tx, 0, 0, &s)));
            sprintf(line, "planes from the image, %s 640x480", name);
            TIME(line, (g->planes_stale[0] = 1, rt_split_stale(g)));
        }
        sprintf(line, "load %s 640x480", name);
        TIME(line, ogles2_vc4_tex_load(&tx, 0, 0, 0, 0, 640, 480, d, 640 * cb));
    }
    unmake();
    if (d)
        FreeVec(d);
}

int main(void)
{
    static const struct { const char *name; GLenum format, type; } f[] = {
        {"RGBA8", GL_RGBA, GL_UNSIGNED_BYTE}, {"RGB8", GL_RGB, GL_UNSIGNED_BYTE},
        {"RGB565", GL_RGB, GL_UNSIGNED_SHORT_5_6_5}, {"RGBA4444", GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4},
        {"RGBA5551", GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1}, {"LUMINANCE", GL_LUMINANCE, GL_UNSIGNED_BYTE},
        {"ALPHA", GL_ALPHA, GL_UNSIGNED_BYTE}, {"LUMINANCE_ALPHA", GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE},
        {"depth 16", GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT}, {"depth 24 stencil 8", GL_DEPTH_STENCIL_OES, GL_UNSIGNED_INT_24_8_OES},
        {"half float", GL_RGBA, GL_HALF_FLOAT_OES},
        {"DXT1 RGB", GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 0}, {"DXT1 RGBA", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0},
        {"DXT3", GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 0}, {"DXT5", GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0},
#ifndef OLD_TREE
        {"ETC1 decoded", GL_ETC1_RGB8_OES, 0}, {"ETC1", GL_ETC1_RGB8_OES, 0}
#endif
    };
    static const UWORD size[][2] = {{1, 1}, {2, 3}, {5, 4}, {8, 8}, {9, 17}, {16, 64}, {33, 31}, {61, 20}, {64, 64},
                                    {70, 100}, {128, 32}, {129, 65}, {200, 120}, {96, 160}};
    int i, j;
    if (OpenDevice((STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest *)&tr, 0))
        return 20;
    TimerBase = tr.tr_node.io_Device;
    ram = AllocVec(RAM_LONGS * 4, MEMF_ANY);
    ram2 = AllocVec(RAM_LONGS * 4, MEMF_ANY);
    if (!ram || !ram2) {
        printf("FAIL: no memory\n");
        return 20;
    }
    for (i = 0; i < (int)(sizeof f / sizeof f[0]); i++) {
        ogles2_tex_decode_etc1 = f[i].format == GL_ETC1_RGB8_OES && f[i].name[4]; /* with probe E, then without */
        for (j = 0; j < (int)(sizeof size / sizeof size[0]); j++) {
            int w = size[j][0], h = size[j][1], levels = 1, m;
            for (m = w > h ? w : h; m > 1; m >>= 1)
                levels++;
            one(f[i].format, f[i].type, w, h, 1, FALSE, f[i].name);
            one(f[i].format, f[i].type, w, h, levels, FALSE, f[i].name);
            if (w == h)
                one(f[i].format, f[i].type, w, h, levels, TRUE, f[i].name);
            if (f[i].type == GL_HALF_FLOAT_OES) {
                negatives = TRUE;
                one(f[i].format, f[i].type, w, h, 1, FALSE, f[i].name);
                one(f[i].format, f[i].type, w, h, levels, w == h, f[i].name);
                negatives = FALSE;
            }
        }
    }
    printf("%s: the Pi 3's textures, %lu checks, %lu wrong\n", wrong ? "FAIL" : "PASS", (unsigned long)checks,
           (unsigned long)wrong);
    for (i = 0; i < 3; i++)
        time_store(f[i].name, f[i].format, f[i].type, 1024, 1024);
    time_store("LUMINANCE", GL_LUMINANCE, GL_UNSIGNED_BYTE, 1024, 1024);
    time_store("half float", GL_RGBA, GL_HALF_FLOAT_OES, 256, 256);
    time_store("DXT1", GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 0, 1024, 1024);
    time_store("DXT5", GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0, 1024, 1024);
#ifndef OLD_TREE
    time_store("ETC1", GL_ETC1_RGB8_OES, 0, 1024, 1024);
    ogles2_tex_decode_etc1 = TRUE;
    time_store("ETC1 decoded", GL_ETC1_RGB8_OES, 0, 1024, 1024);
#endif
    time_load("RGBA8", GL_RGBA, GL_UNSIGNED_BYTE);
    time_load("RGB565", GL_RGB, GL_UNSIGNED_SHORT_5_6_5);
    time_load("half float", GL_RGBA, GL_HALF_FLOAT_OES);
    negatives = TRUE;
    time_load("half float with negative", GL_RGBA, GL_HALF_FLOAT_OES);
    CloseDevice((struct IORequest *)&tr);
    return wrong ? 5 : 0;
}
