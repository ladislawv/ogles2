/*
 * texelcheck: ogles2/texels.c's rows against the per-texel code texture.c,
 * v3d/texture_v3d.c and vc4/texture_vc4.c had before them (2026-12-28,
 * commit 23fe150): the uploads' formats and types, the packing into what
 * both GPUs store, the read-backs; random texels a quarter of which are
 * special values (zeros, subnormals, infinities, NaNs, halfway cases), odd
 * addresses, rows of 1 to 67 texels, and both's times. A NaN may differ in
 * its bits (the old code passed floats through the FPU), nothing else.
 * Needs no GL. Nothing to see. Package m10-2.   usage: texelcheck
 * Lines: PASS / FAIL, then  TEXEL <what> <old ns> -> <new ns> a texel
 */
#include <stdio.h>
#include <string.h>
#include <exec/types.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include <GLES2/gl2.h>
#include "../../ogles2/convert.c"
#include "../../ogles2/texels.c"

struct Device *TimerBase;
static struct timerequest tr;
static ULONG efreq;

/* ---- the code before ---- */
static ULONG f2u(GLfloat f) { union { GLfloat f; ULONG u; } x; x.f = f; return x.u; }
static GLfloat u2f(ULONG u) { union { GLfloat f; ULONG u; } x; x.u = u; return x.f; }
static __attribute__((noinline)) UWORD old_float_to_half(GLfloat f)
{
    ULONG u = f2u(f), s = (u >> 16) & 0x8000, m = u & 0x7fffff;
    LONG e = (LONG)((u >> 23) & 255) - 127 + 15;
    if (((u >> 23) & 255) == 255)
        return (UWORD)(s | 0x7c00 | (m ? 0x200 : 0));
    if (e >= 31)
        return (UWORD)(s | 0x7c00);
    if (e <= 0) {
        ULONG shift, h;
        if (e < -10)
            return (UWORD)s;
        m |= 0x800000;
        shift = (ULONG)(14 - e);
        h = (m >> shift) + ((m >> (shift - 1)) & 1);
        return (UWORD)(s | h);
    }
    return (UWORD)((s | ((ULONG)e << 10) | (m >> 13)) + ((m >> 12) & 1));
}
static inline GLfloat half_to_float(UWORD h)
{
    ULONG s = (ULONG)(h & 0x8000) << 16, e = (h >> 10) & 31, m = h & 1023;
    if (e == 31)
        return u2f(s | 0x7f800000UL | (m << 13));
    if (!e) {
        GLfloat v = (GLfloat)m * (1.0f / 16777216.0f);
        return s ? -v : v;
    }
    return u2f(s | ((e + 112) << 23) | (m << 13));
}
static int components(GLenum format)
{
    return format == GL_RGBA ? 4 : format == GL_RGB ? 3 : format == GL_LUMINANCE_ALPHA ? 2 : 1;
}
static void old_float(ULONG *dst, const UBYTE *s, GLenum format, GLenum type, ULONG w)
{
    int n = components(format), bpc = type == GL_FLOAT ? 4 : 2, c;
    GLfloat *d = (GLfloat *)dst;
    ULONG x;
    for (x = 0; x < w; x++, d += 4) {
        GLfloat v[4];
        for (c = 0; c < n; c++, s += bpc) {
            if (bpc == 4) {
                memcpy(&v[c], s, 4);
            } else {
                UWORD hv;
                memcpy(&hv, s, 2);
                v[c] = half_to_float(hv);
            }
        }
        switch (format) {
        case GL_RGBA:            d[0] = v[0]; d[1] = v[1]; d[2] = v[2]; d[3] = v[3]; break;
        case GL_RGB:             d[0] = v[0]; d[1] = v[1]; d[2] = v[2]; d[3] = 1.0f; break;
        case GL_LUMINANCE_ALPHA: d[0] = d[1] = d[2] = v[0]; d[3] = v[1]; break;
        case GL_LUMINANCE:       d[0] = d[1] = d[2] = v[0]; d[3] = 1.0f; break;
        default: /* GL_ALPHA */  d[0] = d[1] = d[2] = 0.0f; d[3] = v[0]; break;
        }
    }
}
static void old_depth(ULONG *d, const UBYTE *s, GLenum type, ULONG w)
{
    int bpp = type == GL_UNSIGNED_SHORT ? 2 : 4;
    ULONG x;
    for (x = 0; x < w; x++, s += bpp) {
        if (bpp == 2) {
            UWORD v;
            memcpy(&v, s, 2);
            d[x] = v;
        } else {
            ULONG v;
            memcpy(&v, s, 4);
            d[x] = type == GL_UNSIGNED_INT ? v & 0xffffff00UL : v;
        }
    }
}
static void put_le32(UBYTE *d, ULONG v)
{
    d[0] = (UBYTE)v; d[1] = (UBYTE)(v >> 8); d[2] = (UBYTE)(v >> 16); d[3] = (UBYTE)(v >> 24);
}
/* pack_wide: `bytes` a channel 4 or 2; 0: depth, 1: 16-bit depth */
static __attribute__((noinline)) void old_store(UBYTE *d, const ULONG *src, int channels, int bytes, int mode, ULONG n)
{
    ULONG i;
    if (bytes < 2) {
        for (i = 0; i < n; i++)
            if (bytes) {
                *d++ = (UBYTE)src[i];
                *d++ = (UBYTE)(src[i] >> 8);
            } else {
                put_le32(d, src[i]);
                d += 4;
            }
        return;
    }
    for (i = 0; i < n; i++, src += 4) {
        const GLfloat *s = (const GLfloat *)src;
        GLfloat v[4];
        int c;
        switch (channels) {
        case 1: v[0] = mode & TEXELS_ALPHA ? s[3] : s[0]; break;
        case 2: v[0] = s[0]; v[1] = s[3]; break;
        default: v[0] = s[0]; v[1] = s[1]; v[2] = s[2]; v[3] = s[3]; break;
        }
        for (c = 0; c < channels; c++) {
            if (bytes == 2) {
                UWORD hv = old_float_to_half(v[c]);
                *d++ = (UBYTE)hv;
                *d++ = (UBYTE)(hv >> 8);
            } else {
                put_le32(d, f2u(v[c]));
                d += 4;
            }
        }
    }
}
static void le16(UBYTE *d, ULONG v)
{
    d[0] = (UBYTE)v;
    d[1] = (UBYTE)(v >> 8);
}
static void old_plane(UBYTE *d, const ULONG *s, BOOL negative, ULONG n)
{
    const GLfloat *v = (const GLfloat *)s;
    ULONG i;
    for (i = 0; i < n; i++, d += 2)
        if (negative)
            le16(d, v[i * 4] < 0.0f ? old_float_to_half(-v[i * 4]) : 0);
        else
            le16(d, v[i * 4] < 0.0f ? 0 : old_float_to_half(v[i * 4]));
}
static BOOL old_below(const ULONG *s, ULONG n)
{
    ULONG i;
    for (i = 0; i < n; i++)
        if (((const GLfloat *)s)[i] < 0.0f)
            return TRUE;
    return FALSE;
}
static void old_load_halves(ULONG *d, const UBYTE *s, ULONG n)
{
    ULONG i;
    for (i = 0; i < n * 4; i++, s += 2)
        ((GLfloat *)d)[i] = half_to_float((UWORD)(s[0] | (s[1] << 8)));
}
static void old_load_depth(ULONG *d, const UBYTE *s, int bytes, ULONG n)
{
    ULONG i;
    for (i = 0; i < n; i++, s += bytes)
        d[i] = bytes == 2 ? (ULONG)s[0] | ((ULONG)s[1] << 8)
                          : (ULONG)s[0] | ((ULONG)s[1] << 8) | ((ULONG)s[2] << 16) | ((ULONG)s[3] << 24);
}
static __attribute__((noinline)) void old_load_bytes(ULONG *dst, const UBYTE *s, GLenum stored, int mode, ULONG n)
{
    UBYTE *d = (UBYTE *)dst;
    ULONG i;
    UWORD v;
    for (i = 0; i < n; i++, d += 4) {
        switch (stored) {
        case GL_UNSIGNED_SHORT_5_6_5:
            v = (UWORD)(s[0] | (s[1] << 8)); s += 2;
            d[0] = (UBYTE)(((v >> 11) & 31) * 255 / 31);
            d[1] = (UBYTE)(((v >> 5) & 63) * 255 / 63);
            d[2] = (UBYTE)((v & 31) * 255 / 31);
            d[3] = 255;
            break;
        case GL_UNSIGNED_SHORT_4_4_4_4:
            v = (UWORD)(s[0] | (s[1] << 8)); s += 2;
            d[0] = (UBYTE)(((v >> 12) & 15) * 17);
            d[1] = (UBYTE)(((v >> 8) & 15) * 17);
            d[2] = (UBYTE)(((v >> 4) & 15) * 17);
            d[3] = (UBYTE)((v & 15) * 17);
            break;
        case GL_UNSIGNED_SHORT_5_5_5_1:
            v = (UWORD)(s[0] | (s[1] << 8)); s += 2;
            d[0] = (UBYTE)(((v >> 11) & 31) * 255 / 31);
            d[1] = (UBYTE)(((v >> 6) & 31) * 255 / 31);
            d[2] = (UBYTE)(((v >> 1) & 31) * 255 / 31);
            d[3] = (v & 1) ? 255 : 0;
            break;
        case GL_LUMINANCE:
            d[0] = d[1] = d[2] = mode & TEXELS_ALPHA ? 0 : s[0];
            d[3] = mode & TEXELS_ALPHA ? s[0] : 255;
            s++;
            break;
        case GL_LUMINANCE_ALPHA:
            d[0] = d[1] = d[2] = s[0]; d[3] = s[1]; s += 2;
            break;
        default:
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
            d[3] = mode & TEXELS_ONE ? 255 : s[3];
            s += 4;
            break;
        }
    }
}
static UBYTE float_byte(GLfloat v)
{
    return v <= 0.0f ? 0 : v >= 1.0f ? 255 : (UBYTE)(v * 255.0f + 0.5f);
}
/* The same without the rounding of the product to a float's 24 bits
 * (fsglmul), which takes a value one bit's step below an edge over it; for a
 * half's value, all that comes here, the product is exact in both */
static UBYTE exact_byte(GLfloat v)
{
    if (v != v)
        return 0; /* what the A1200 made of a NaN */
    return v <= 0.0f ? 0 : v >= 1.0f ? 255 : (UBYTE)((double)v * 255.0 + 0.5);
}
static void old_float_bytes(ULONG *dst, const ULONG *src, int mode, ULONG n)
{
    const GLfloat *s = (const GLfloat *)src;
    UBYTE *d = (UBYTE *)dst;
    ULONG i;
    for (i = 0; i < n * 4; i++)
        d[i] = exact_byte(s[i]);
    if (mode & TEXELS_ONE)
        for (i = 3; i < n * 4; i += 4)
            d[i] = 255;
}

/* ---- the check ---- */
#define N 4096
static ULONG in[N * 4 + 8], old[N * 4 + 8], new[N * 4 + 8];
static unsigned long checks, wrong;
static ULONG seed = 1;

static ULONG rnd(void)
{
    seed = seed * 1664525UL + 1013904223UL;
    return seed >> 8 ^ seed << 13;
}

static double now(void)
{
    struct EClockVal v;
    ReadEClock(&v);
    return ((double)v.ev_hi * 4294967296.0 + v.ev_lo) * 1e9 / (double)efreq;
}

/* What the input holds: random bits (halves, words); floats near what halves
 * keep; floats from 0 to 1 and a little above; a quarter special but in a
 * picture's (for the times) */
enum { BITS, FLOATS, UNIT, PICTURE, HALVES };
static void fill(int kind)
{
    static const ULONG fl[] = {0, 0x80000000, 0x3f800000, 0xbf800000, 0x7f800000, 0xff800000, 0x80000001, 0x807fffff,
                               0xc7800000, 1, 0x007fffff, 0x00800000, 0x387fffff, 0x38800000, 0x38801000, 0x38800fff,
                               0x477fefff, 0x477ff000, 0x47800000, 0x477fffff, 0x33000000, 0x32ffffff, 0x33800000,
                               0x3f000000, 0x3effffff, 0x3b000000, 0x47ffffff, 0x3f801000, 0x3f803000, 0x3f800001,
                               0x3b008080, 0x3b008081, 0x3b008082, 0x3b7fffff, 0x3b800000, 0x3afffffe, 0x3f7fffff,
                               0x7fc00000, 0x7f800001, 0xffffffff, 0xffc00000};
    static const ULONG bi[] = {0, 0x80008000, 0x7c007c00, 0xfc00fc00, 0x7c017e00, 0x03ff0001, 0x83ff0400, 0x7bff3c00,
                               0x80818283, 0x7f7f7f7f, 0xffffffff, 0x0000ffff, 0xffff0000, 0x7fffffff, 0x3c003800};
    ULONG i, r;
    for (i = 0; i < N * 4 + 8; i++) {
        r = rnd();
        if (kind == PICTURE)
            in[i] = 0x3c800000UL + (r & 0x03ffffff);
        else if (kind == HALVES) /* 0.03 to 2 */
            in[i] = 0x28002800UL + (r & 0x17ff17ffUL);
        else if (!(r & 3))
            in[i] = kind != BITS ? fl[(r >> 4) % (sizeof(fl) / 4)]
                                 : bi[(r >> 4) % (sizeof(bi) / 4)];
        else if (kind == UNIT) /* half of them within a few bits of a byte's edge */
            in[i] = r & 16 ? f2u(((GLfloat)(r >> 8 & 255) + 0.5f) / 255.0f) + (r >> 20 & 7) - 3
                           : 0x3a800000UL + (rnd() & 0x7ffffff);
        else if (kind == FLOATS) /* mostly -2 to 2 and the halves' range, half of them halfway between halves */
            in[i] = (rnd() & 0x80000000UL) | (((r >> 4 & 3) ? 112 + (r >> 6 & 15) : 90 + (r >> 6) % 70) << 23) |
                    (r & 1024 ? (rnd() & 0x7ff000) | 0x1000 : rnd() & 0x7fffff);
        else
            in[i] = rnd();
    }
}

static BOOL nan_or_same(ULONG a, ULONG b, ULONG magnitude, ULONG inf)
{
    return a == b || ((a & magnitude) > inf && (b & magnitude) > inf);
}

/* old and new; `size` of a value: 4 floats, 5 the GPU's floats, 2 the GPU's
 * halves (NaNs alike), 1 bits */
static BOOL compare(const char *what, int size)
{
    ULONG i;
    checks++;
    for (i = 0; i < N * 4 + 8; i++) {
        ULONG o = old[i], w = new[i];
        BOOL ok = o == w;
        if (!ok && size == 4)
            ok = nan_or_same(o, w, 0x7fffffff, 0x7f800000);
        if (!ok && size == 5)
            ok = nan_or_same(swap32(o), swap32(w), 0x7fffffff, 0x7f800000);
        if (!ok && size == 2) {
            ULONG a = swap_two(o), b = swap_two(w);
            ok = nan_or_same(a >> 16, b >> 16, 0x7fff, 0x7c00) && nan_or_same(a & 0xffff, b & 0xffff, 0x7fff, 0x7c00);
        }
        if (!ok) {
            if (wrong++ < 40)
                printf("%s: word %lu is %08lx, not %08lx\n", what, (unsigned long)i, (unsigned long)w,
                       (unsigned long)o);
            return FALSE;
        }
    }
    return TRUE;
}

#define ROWS(NAME, SIZE, TIME, OLD, NEW)                                                            \
    do {                                                                                            \
        static const ULONG lens[] = {N, 1, 2, 3, 5, 8, 31, 67};                                     \
        double t0, t1, t2, best0 = 1e12, best1 = 1e12;                                              \
        int r;                                                                                      \
        for (r = 0; r < 24; r++) {                                                                  \
            ULONG n = lens[r % 8], off = r < 8 ? 0 : (ULONG)r & 3;                                  \
            const UBYTE *s = (const UBYTE *)in + off;                                               \
            memset(old, 0xAA, sizeof(old));                                                         \
            memset(new, 0xAA, sizeof(new));                                                         \
            t0 = now(); OLD; t1 = now(); NEW; t2 = now();                                           \
            if (!compare(NAME, SIZE)) break;                                                        \
            if (n == N) {                                                                           \
                if (t1 - t0 < best0) best0 = t1 - t0;                                               \
                if (t2 - t1 < best1) best1 = t2 - t1;                                               \
            }                                                                                       \
        }                                                                                           \
        if (TIME) printf("TEXEL %-28s %4ld.%ld -> %3ld.%ld\n", NAME, (long)(best0 / N),              \
                         (long)(best0 * 10 / N) % 10, (long)(best1 / N), (long)(best1 * 10 / N) % 10); \
    } while (0)

int main(void)
{
    static const GLenum formats[] = {GL_RGBA, GL_RGB, GL_LUMINANCE_ALPHA, GL_LUMINANCE, GL_ALPHA};
    static const char *const names[] = {"rgba", "rgb", "luminance alpha", "luminance", "alpha"};
    static const GLenum depths[] = {GL_UNSIGNED_SHORT, GL_UNSIGNED_INT, 0x84FA /* GL_UNSIGNED_INT_24_8_OES */};
    static const struct { const char *name; GLenum stored; int mode; } bytes[] = {
        {"read 565", GL_UNSIGNED_SHORT_5_6_5, TEXELS_ONE}, {"read 4444", GL_UNSIGNED_SHORT_4_4_4_4, 0},
        {"read 5551", GL_UNSIGNED_SHORT_5_5_5_1, 0}, {"read luminance", GL_LUMINANCE, TEXELS_ONE},
        {"read alpha", GL_LUMINANCE, TEXELS_ALPHA}, {"read luminance alpha", GL_LUMINANCE_ALPHA, 0},
        {"read rgba", GL_RGBA, 0}, {"read rgbx", GL_RGBA, TEXELS_ONE}};
    static const int channels[] = {1, 1, 2, 4};
    static const int modes[] = {0, TEXELS_ALPHA, 0, 0};
    struct EClockVal e;
    char name[64];
    int i, k;
    if (OpenDevice("timer.device", UNIT_ECLOCK, (struct IORequest *)&tr, 0)) {
        printf("FAIL: no timer.device\n");
        return 20;
    }
    TimerBase = tr.tr_node.io_Device;
    efreq = ReadEClock(&e);

    for (k = 0; k < 2; k++) { /* anything; then what a picture holds, for the times */
        fill(k ? HALVES : BITS);
        for (i = 0; i < 5; i++) {
            sprintf(name, "half %s", names[i]);
            ROWS(name, 4, k, old_float(old, s, formats[i], GL_HALF_FLOAT_OES, n),
                 ogles2_texels_float(new, s, formats[i], GL_HALF_FLOAT_OES, n));
        }
        ROWS("read half rgba", 4, k, old_load_halves(old, s, n), ogles2_texels_load_halves(new, s, n));
        fill(k ? PICTURE : FLOATS);
        for (i = 0; i < 5; i++) {
            sprintf(name, "float %s", names[i]);
            ROWS(name, 4, k, old_float(old, s, formats[i], GL_FLOAT, n),
                 ogles2_texels_float(new, s, formats[i], GL_FLOAT, n));
        }
        for (i = 0; i < 4; i++) {
            const char *a = modes[i] ? ", alpha" : "";
            sprintf(name, "store float x %d%s", channels[i], a);
            ROWS(name, 5, k, old_store((UBYTE *)old, (const ULONG *)s, channels[i], 4, modes[i], n),
                 ogles2_texels_store_floats((UBYTE *)new, (const ULONG *)s, channels[i], modes[i], n));
            sprintf(name, "store half x %d%s", channels[i], a);
            ROWS(name, 2, k, old_store((UBYTE *)old, (const ULONG *)s, channels[i], 2, modes[i], n),
                 ogles2_texels_store_halves((UBYTE *)new, (const ULONG *)s, channels[i], modes[i], n));
        }
        ROWS("store plane", 2, k, old_plane((UBYTE *)old, (const ULONG *)s, FALSE, n),
             ogles2_texels_store_plane((UBYTE *)new, (const ULONG *)s, FALSE, n));
        ROWS("store plane, below 0", 2, k, old_plane((UBYTE *)old, (const ULONG *)s, TRUE, n),
             ogles2_texels_store_plane((UBYTE *)new, (const ULONG *)s, TRUE, n));
        ROWS("below 0", 1, k, *old = (ULONG)(old_below((const ULONG *)s, n) != 0),
             *new = (ULONG)(ogles2_texels_below((const ULONG *)s, n) != 0));
        fill(k ? PICTURE : UNIT);
        ROWS("floats as bytes", 1, k, old_float_bytes(old, (const ULONG *)s, 0, n),
             ogles2_texels_float_bytes(new, (const ULONG *)s, 0, n));
        ROWS("floats as bytes, alpha 1", 1, k, old_float_bytes(old, (const ULONG *)s, TEXELS_ONE, n),
             ogles2_texels_float_bytes(new, (const ULONG *)s, TEXELS_ONE, n));
        fill(BITS);
        for (i = 0; i < 3; i++) {
            sprintf(name, "depth %s", i == 0 ? "16" : i == 1 ? "32" : "24 8");
            ROWS(name, 1, k, old_depth(old, s, depths[i], n), ogles2_texels_depth(new, s, depths[i], n));
        }
        ROWS("store depth 16", 1, k, old_store((UBYTE *)old, (const ULONG *)s, 1, 1, 0, n),
             ogles2_texels_store_depth16((UBYTE *)new, (const ULONG *)s, n));
        ROWS("store depth 24", 1, k, old_store((UBYTE *)old, (const ULONG *)s, 1, 0, 0, n),
             ogles2_swap_indices32(new, (const ULONG *)s, n, 0));
        ROWS("read depth 16", 1, k, old_load_depth(old, s, 2, n), ogles2_texels_load_depth16(new, s, n));
        ROWS("read depth 24", 1, k, old_load_depth(old, s, 4, n), ogles2_swap_indices32(new, (const ULONG *)s, n, 0));
        for (i = 0; i < 8; i++)
            ROWS(bytes[i].name, 1, k, old_load_bytes(old, s, bytes[i].stored, bytes[i].mode, n),
                 ogles2_texels_load_bytes(new, s, bytes[i].stored, bytes[i].mode, n));
    }
    /* each edge between two bytes, one bit's step at a time */
    for (i = 0; i < 256; i++) {
        ULONG u = f2u(((GLfloat)i + 0.5f) / 255.0f) - 64, j;
        for (j = 0; j < 128 && !wrong; j++, u++) {
            if (to_byte(u) != exact_byte(u2f(u))) {
                printf("%08lx as a byte is %lu, not %d\n", (unsigned long)u, (unsigned long)to_byte(u),
                       exact_byte(u2f(u)));
                wrong++;
            }
        }
        checks++;
    }
    /* every half, to a float and to a byte, but the NaNs' */
    for (i = 0; i < 0x10000; i++)
        if ((i & 0x7fff) <= 0x7c00) {
            ULONG u = half_bits((ULONG)i);
            if (u != f2u(half_to_float((UWORD)i)) || to_byte(u) != float_byte(half_to_float((UWORD)i)) ||
                to_half(u) != (ULONG)i) {
                if (wrong++ < 40)
                    printf("the half %04x: %08lx\n", i, (unsigned long)u);
            }
        }
    checks++;
    printf("%s: texel rows, %lu checks, %lu wrong\n", wrong ? "FAIL" : "PASS", checks, wrong);
    CloseDevice((struct IORequest *)&tr);
    return wrong ? 5 : 0;
}
