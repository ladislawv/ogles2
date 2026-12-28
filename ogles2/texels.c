/*
 * Rows of texels (texels.h), for both backends: a loop for each format, on
 * the values' bits, where texture.c, v3d/texture_v3d.c and
 * vc4/texture_vc4.c had a call and a switch for each texel or channel (a
 * half-float texel took 370 ns from glTexImage2D to the GPU's memory;
 * ogles3's texels.c). tests/perf/texelcheck.c compares every one with the
 * code it replaced, special values too.
 *
 * MIT licence (LICENSE).
 */
#pragma GCC optimize ("O2") /* as fast as -O3, a third of its size (ogles3) */
#include <string.h>
#include "texels.h"
#include "convert.h"

#define ONE_F 0x3f800000UL /* 1.0f */

static __inline__ ULONG swap32(ULONG v)
{
    __asm__("ror.w #8,%0\n\tswap %0\n\tror.w #8,%0" : "+d"(v) : : "cc");
    return v;
}
/* The low word's bytes exchanged */
static __inline__ UWORD swap16(ULONG v)
{
    __asm__("ror.w #8,%0" : "+d"(v) : : "cc");
    return (UWORD)v;
}
/* Two 16-bit values, each one's bytes exchanged */
static __inline__ ULONG swap_two(ULONG v)
{
    return ((v & 0x00ff00ffUL) << 8) | ((v >> 8) & 0x00ff00ffUL);
}

static __inline__ ULONG bits_of(GLfloat f)
{
    union { GLfloat f; ULONG u; } c;
    c.f = f;
    return c.u;
}

UWORD ogles2_float_to_half(GLfloat f)
{
    ULONG u = bits_of(f), s = (u >> 16) & 0x8000, m = u & 0x7fffff;
    LONG e = (LONG)((u >> 23) & 255) - 127 + 15;
    if (((u >> 23) & 255) == 255)
        return (UWORD)(s | 0x7c00 | (m ? 0x200 : 0));
    if (e >= 31)
        return (UWORD)(s | 0x7c00); /* too large: infinity */
    if (e <= 0) {                   /* a subnormal half, or zero */
        ULONG shift, h;
        if (e < -10)
            return (UWORD)s;
        m |= 0x800000;
        shift = (ULONG)(14 - e);
        h = (m >> shift) + ((m >> (shift - 1)) & 1);
        return (UWORD)(s | h);
    }
    return (UWORD)((s | ((ULONG)e << 10) | (m >> 13)) + ((m >> 12) & 1)); /* a carry rounds the exponent up */
}

/* A half's bits as a float's: subnormals, infinity and NaN apart, and zero,
 * which is common, without the call (on Emu68 a call and its return cost
 * several times the rest: ogles3) */
static ULONG __attribute__((noinline)) rare_half(ULONG h)
{
    ULONG s = (h & 0x8000) << 16, m = h & 1023;
    if (h & 0x7c00)
        return s | 0x7f800000UL | (m << 13);
    return s | bits_of((GLfloat)m * (1.0f / 16777216.0f));
}
static __inline__ ULONG half_bits(ULONG h)
{
    ULONG m = h & 0x7fff;
    if (m - 0x0400 < 0x7c00 - 0x0400)
        return ((h & 0x8000) << 16) | ((m << 13) + 0x38000000UL);
    return m ? rare_half(h) : h << 16;
}
/* And back */
static ULONG __attribute__((noinline)) rare_float(ULONG u)
{
    union { ULONG u; GLfloat f; } c;
    c.u = u;
    return ogles2_float_to_half(c.f);
}
static __inline__ ULONG to_half(ULONG u)
{
    ULONG m = u & 0x7fffffffUL;
    if (m - 0x38800000UL < 0x47800000UL - 0x38800000UL)
        return ((u >> 16) & 0x8000) | (((m - 0x38000000UL) >> 13) + ((u >> 12) & 1));
    return m ? rare_float(u) : u >> 16;
}

/* The formats' channels out of the values GET gives of consecutive T */
#define FLOAT_ROWS(T, GET)                                                     \
    {                                                                          \
        const T *p = (const T *)s;                                             \
        ULONG v;                                                               \
        switch (format) {                                                      \
        case GL_RGBA:                                                          \
            for (; n; n--, p += 4, d += 4) {                                   \
                d[0] = GET(p[0]); d[1] = GET(p[1]); d[2] = GET(p[2]); d[3] = GET(p[3]); \
            }                                                                  \
            return;                                                            \
        case GL_RGB:                                                           \
            for (; n; n--, p += 3, d += 4) {                                   \
                d[0] = GET(p[0]); d[1] = GET(p[1]); d[2] = GET(p[2]); d[3] = ONE_F; \
            }                                                                  \
            return;                                                            \
        case GL_LUMINANCE_ALPHA:                                               \
            for (; n; n--, p += 2, d += 4) {                                   \
                v = GET(p[0]); d[0] = v; d[1] = v; d[2] = v; d[3] = GET(p[1]); \
            }                                                                  \
            return;                                                            \
        case GL_LUMINANCE:                                                     \
            for (; n; n--, p++, d += 4) {                                      \
                v = GET(p[0]); d[0] = v; d[1] = v; d[2] = v; d[3] = ONE_F;     \
            }                                                                  \
            return;                                                            \
        default: /* GL_ALPHA */                                                \
            for (; n; n--, p++, d += 4) {                                      \
                d[0] = 0; d[1] = 0; d[2] = 0; d[3] = GET(p[0]);                \
            }                                                                  \
            return;                                                            \
        }                                                                      \
    }
#define SAME(v) (v)

void ogles2_texels_float(ULONG *d, const UBYTE *s, GLenum format, GLenum type, ULONG n)
{
    if (type != GL_FLOAT)
        FLOAT_ROWS(UWORD, half_bits)
    if (format == GL_RGBA) {
        memcpy(d, s, n * 16);
        return;
    }
    FLOAT_ROWS(ULONG, SAME)
}

void ogles2_texels_depth(ULONG *d, const UBYTE *s, GLenum type, ULONG n)
{
    const UWORD *h = (const UWORD *)s;
    const ULONG *w = (const ULONG *)s;
    if (type == GL_UNSIGNED_SHORT)
        for (; n; n--)
            *d++ = *h++;
    else if (type == GL_UNSIGNED_INT) /* 24 bits kept */
        for (; n; n--)
            *d++ = *w++ & 0xffffff00UL;
    else /* GL_UNSIGNED_INT_24_8_OES: the low byte is the stencil */
        memcpy(d, s, n * 4);
}

void ogles2_texels_store_floats(UBYTE *dst, const ULONG *s, int channels, int mode, ULONG n)
{
    ULONG *d = (ULONG *)dst;
    if (channels == 4) {
        ogles2_swap_indices32(d, s, n * 4, 0);
    } else if (channels == 2) {
        for (; n; n--, s += 4) {
            *d++ = swap32(s[0]);
            *d++ = swap32(s[3]);
        }
    } else {
        if (mode & TEXELS_ALPHA)
            s += 3;
        for (; n; n--, s += 4)
            *d++ = swap32(s[0]);
    }
}

void ogles2_texels_store_halves(UBYTE *dst, const ULONG *s, int channels, int mode, ULONG n)
{
    ULONG *d = (ULONG *)dst;
    UWORD *h = (UWORD *)dst;
    if (channels == 4) {
        for (; n; n--, s += 4) {
            *d++ = swap_two((to_half(s[0]) << 16) | to_half(s[1]));
            *d++ = swap_two((to_half(s[2]) << 16) | to_half(s[3]));
        }
    } else if (channels == 2) {
        for (; n; n--, s += 4)
            *d++ = swap_two((to_half(s[0]) << 16) | to_half(s[3]));
    } else {
        if (mode & TEXELS_ALPHA)
            s += 3;
        for (; n; n--, s += 4)
            *h++ = swap16(to_half(s[0]));
    }
}

/* Below zero: not -0, not a NaN with the sign */
#define BELOW(u) ((u) - 0x80000001UL < 0x7f800000UL)
void ogles2_texels_store_plane(UBYTE *dst, const ULONG *s, BOOL negative, ULONG n)
{
    UWORD *h = (UWORD *)dst;
    ULONG u;
    if (negative)
        for (; n; n--, s += 4) {
            u = *s;
            *h++ = BELOW(u) ? swap16(to_half(u & 0x7fffffffUL)) : 0;
        }
    else
        for (; n; n--, s += 4) {
            u = *s;
            *h++ = BELOW(u) ? 0 : swap16(to_half(u));
        }
}

BOOL ogles2_texels_below(const ULONG *s, ULONG n)
{
    for (; n >= 4; n -= 4, s += 4) /* a sign is rare: four at once */
        if ((LONG)(s[0] | s[1] | s[2] | s[3]) < 0 && (BELOW(s[0]) || BELOW(s[1]) || BELOW(s[2]) || BELOW(s[3])))
            return TRUE;
    for (; n; n--, s++)
        if (BELOW(*s))
            return TRUE;
    return FALSE;
}

void ogles2_texels_store_depth16(UBYTE *dst, const ULONG *s, ULONG n)
{
    UWORD *h = (UWORD *)dst;
    for (; n; n--)
        *h++ = swap16(*s++);
}

void ogles2_texels_load_halves(ULONG *d, const UBYTE *s, ULONG n)
{
    const ULONG *w = (const ULONG *)s;
    ULONG v;
    for (n *= 2; n; n--, d += 2) {
        v = *w++;
        v = swap_two(v);
        d[0] = half_bits(v >> 16);
        d[1] = half_bits(v & 0xffff);
    }
}

void ogles2_texels_load_depth16(ULONG *d, const UBYTE *s, ULONG n)
{
    const UWORD *h = (const UWORD *)s;
    ULONG v;
    for (; n; n--) {
        v = *h++;
        *d++ = swap16(v);
    }
}

/* The packed types' channels as a byte in its place, made at the first use */
static ULONG r5[32], g6[64], g5[32], b5[32];
static BOOL tables_made;
static void __attribute__((noinline)) make_tables(void)
{
    ULONG i;
    for (i = 0; i < 32; i++) {
        ULONG v = i * 255 / 31;
        r5[i] = v << 24;
        g5[i] = v << 16;
        b5[i] = v << 8;
    }
    for (i = 0; i < 64; i++)
        g6[i] = (i * 255 / 63) << 16;
    tables_made = TRUE;
}

void ogles2_texels_load_bytes(ULONG *d, const UBYTE *s, GLenum stored, int mode, ULONG n)
{
    const UWORD *h = (const UWORD *)s;
    ULONG v;
    if (!tables_made)
        make_tables();
    switch (stored) {
    case GL_UNSIGNED_SHORT_5_6_5:
        for (; n; n--) {
            v = *h++;
            v = swap16(v);
            *d++ = r5[v >> 11] | g6[(v >> 5) & 63] | b5[v & 31] | 255;
        }
        return;
    case GL_UNSIGNED_SHORT_4_4_4_4:
        for (; n; n--) { /* each digit twice */
            v = *h++;
            v = swap16(v);
            v = (v & 0xf000) << 12 | (v & 0x0f00) << 8 | (v & 0x00f0) << 4 | (v & 0x000f);
            *d++ = v | v << 4;
        }
        return;
    case GL_UNSIGNED_SHORT_5_5_5_1:
        for (; n; n--) {
            v = *h++;
            v = swap16(v);
            *d++ = r5[v >> 11] | g5[(v >> 6) & 31] | b5[(v >> 1) & 31] | (v & 1 ? 255 : 0);
        }
        return;
    case GL_LUMINANCE:
        if (mode & TEXELS_ALPHA)
            for (; n; n--)
                *d++ = *s++;
        else
            for (; n; n--) {
                v = *s++;
                v |= v << 8;
                *d++ = v << 16 | (v & 0xff00) | 255;
            }
        return;
    case GL_LUMINANCE_ALPHA:
        for (; n; n--) {
            v = *h++;
            *d++ = (v & 0xff00) << 16 | (v & 0xff00) << 8 | v;
        }
        return;
    default: /* GL_RGBA */
        if ((const ULONG *)s != d)
            memcpy(d, s, n * 4);
        if (mode & TEXELS_ONE)
            for (; n; n--)
                *d++ |= 255;
        return;
    }
}

/* A float's bits to a byte, exactly v * 255 rounded to the nearest: 255 from
 * 1 up, 0 below 1/512, for all with a sign and for a NaN */
static __inline__ ULONG to_byte(ULONG u)
{
    if (u - 0x3b000000UL < 0x3f800000UL - 0x3b000000UL) /* the product of 32 bits less its places but one */
        return ((((u & 0x7fffff) | 0x800000) * 255 >> (149 - (u >> 23))) + 1) >> 1;
    return u - 0x3f800000UL <= 0x7f800000UL - 0x3f800000UL ? 255 : 0;
}

void ogles2_texels_float_bytes(ULONG *d, const ULONG *s, int mode, ULONG n)
{
    if (mode & TEXELS_ONE)
        for (; n; n--, s += 4)
            *d++ = to_byte(s[0]) << 24 | to_byte(s[1]) << 16 | to_byte(s[2]) << 8 | 255;
    else
        for (; n; n--, s += 4)
            *d++ = to_byte(s[0]) << 24 | to_byte(s[1]) << 16 | to_byte(s[2]) << 8 | to_byte(s[3]);
}

/* ---- the 16-bit packings (ogles3's 604f542 and b303921:
 * a texel a word store cost a third of a 16-bit upload's time) ---- */

/* An RGBA8 texel read as one long (R in the top byte) into each packing. */
#define PK565(c) (((c) >> 16 & 0xF800) | ((c) >> 13 & 0x07E0) | ((c) >> 11 & 0x001F))
#define PK4444(c) (((c) >> 16 & 0xF000) | ((c) >> 12 & 0x0F00) | ((c) >> 8 & 0x00F0) | ((c) >> 4 & 0x000F))
#define PK5551(c) (((c) >> 16 & 0xF800) | ((c) >> 13 & 0x07C0) | ((c) >> 10 & 0x003E) | ((c) >> 7 & 1))
/* Two 16-bit texels (the first in the top half) little-endian each: the
 * GPU's bytes in one long. */
#define LE16X2(v) (((v) >> 8 & 0x00FF00FFUL) | ((v) << 8 & 0xFF00FF00UL))
#define PACK16(PK)                                              \
    do {                                                        \
        i = 0;                                                  \
        if (!((ULONG)d & 3))                                    \
            for (; i + 1 < n; i += 2, d += 4) {                 \
                c = ((ULONG)PK(p[i]) << 16) | PK(p[i + 1]);     \
                *(ULONG *)d = LE16X2(c);                        \
            }                                                   \
        for (; i < n; i++, d += 2) {                            \
            ULONG v = PK(p[i]);                                 \
            d[0] = (UBYTE)v;                                    \
            d[1] = (UBYTE)(v >> 8);                             \
        }                                                       \
    } while (0)

void ogles2_pack16(GLenum type, const UBYTE *s, UBYTE *d, ULONG n)
{
    const ULONG *p = (const ULONG *)s;
    ULONG i, c;
    if (type == GL_UNSIGNED_SHORT_5_6_5)
        PACK16(PK565);
    else if (type == GL_UNSIGNED_SHORT_4_4_4_4)
        PACK16(PK4444);
    else
        PACK16(PK5551);
}

void ogles2_swap16(const UBYTE *s, UBYTE *d, ULONG n)
{
    if (!(((ULONG)s | (ULONG)d) & 3)) {
        const ULONG *p = (const ULONG *)s;
        ULONG *q = (ULONG *)d, v;
        for (; n >= 2; n -= 2) {
            v = *p++;
#ifdef __m68k__ /* four instructions, not LE16X2's seven (ogles3: 64 glTexImage2D of 256x256 RGB565, 40 -> 36 ms) */
            __asm__("ror.w #8,%0\n\tswap %0\n\tror.w #8,%0\n\tswap %0" : "+d"(v));
            *q++ = v;
#else
            *q++ = LE16X2(v);
#endif
        }
        s = (const UBYTE *)p;
        d = (UBYTE *)q;
    }
    for (; n; n--, s += 2, d += 2) {
        d[0] = s[1];
        d[1] = s[0];
    }
}
