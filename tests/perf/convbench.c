/*
 * convbench: ogles2/convert.c's vertex conversions and 16- and 32-bit indices
 * against those they replaced (2026-12-28): first every result compared (each
 * type, 1 to 4 components, strides, odd addresses, 0 to 39 elements; indices
 * less a smallest one), then both timed. Needs no GL. Nothing to see. Package
 * m10-2.   usage: convbench
 * Lines: PASS / FAIL, then  CONV <format> <stride> <old ns> / <new ns> a call,
 * for 4, 24, 64 and 1000 elements
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include <GLES2/gl2.h>
#include "../../ogles2/convert.c"

struct Device *TimerBase;
static struct timerequest tr;
static ULONG efreq;

static double now_us(void)
{
    struct EClockVal e;
    ReadEClock(&e);
    return ((double)e.ev_hi * 4294967296.0 + (double)e.ev_lo) * 1e6 / (double)efreq;
}

/* v3d/draw_v3d.c's until 2026-12-28 (commit 010b5f3) */
static ULONG old_le32(ULONG x)
{
    return (x >> 24) | ((x >> 8) & 0xff00UL) | ((x << 8) & 0xff0000UL) | (x << 24);
}

#define old_SWAP4 "ror.w #8,%%d0\n\tswap %%d0\n\tror.w #8,%%d0\n\t" \
              "ror.w #8,%%d1\n\tswap %%d1\n\tror.w #8,%%d1\n\t" \
              "ror.w #8,%%d2\n\tswap %%d2\n\tror.w #8,%%d2\n\t" \
              "ror.w #8,%%d3\n\tswap %%d3\n\tror.w #8,%%d3\n\t"

/* n longs from s to d in the other byte order. */
static void old_swap_longs(ULONG *d, const ULONG *s, ULONG n)
{
    ULONG q;
    for (q = n >> 2; q; q--)
        __asm__ volatile("movem.l (%0)+,%%d0-%%d3\n\t" old_SWAP4
                         "movem.l %%d0-%%d3,(%1)\n\t"
                         "lea (16,%1),%1"
                         : "+a"(s), "+a"(d) : : "d0", "d1", "d2", "d3", "memory");
    for (n &= 3; n; n--)
        *d++ = old_le32(*s++);
}

static __attribute__((noinline)) void old_convert_elems(UBYTE *dst, ULONG dst_stride, const UBYTE *src, ULONG src_stride,
                          ULONG count, GLint n, GLenum type)
{
    ULONG i;
    int k;
    switch (type) {
    case GL_FLOAT:
    case GL_FIXED:
        /* Word loads straight from the array (the 68020 reads any address;
         * -fno-strict-aliasing): the copy is most of a draw's CPU time. */
        if (src_stride == (ULONG)n * 4 && dst_stride == src_stride) {
            old_swap_longs((ULONG *)dst, (const ULONG *)src, count * (ULONG)n);
            break;
        }
        /* Strided (a position in a 4-float slot, interleaved arrays): one
         * movem each way a vertex. */
        if (n == 4) {
            for (i = 0; i < count; i++, src += src_stride, dst += dst_stride)
                __asm__ volatile("movem.l (%0),%%d0-%%d3\n\t" old_SWAP4 "movem.l %%d0-%%d3,(%1)"
                                 : : "a"(src), "a"(dst) : "d0", "d1", "d2", "d3", "memory");
            break;
        }
        if (n == 3) {
            for (i = 0; i < count; i++, src += src_stride, dst += dst_stride)
                __asm__ volatile("movem.l (%0),%%d0-%%d2\n\t"
                                 "ror.w #8,%%d0\n\tswap %%d0\n\tror.w #8,%%d0\n\t"
                                 "ror.w #8,%%d1\n\tswap %%d1\n\tror.w #8,%%d1\n\t"
                                 "ror.w #8,%%d2\n\tswap %%d2\n\tror.w #8,%%d2\n\t"
                                 "movem.l %%d0-%%d2,(%1)"
                                 : : "a"(src), "a"(dst) : "d0", "d1", "d2", "memory");
            break;
        }
        if (n == 2) {
            for (i = 0; i < count; i++, src += src_stride, dst += dst_stride)
                __asm__ volatile("movem.l (%0),%%d0-%%d1\n\t"
                                 "ror.w #8,%%d0\n\tswap %%d0\n\tror.w #8,%%d0\n\t"
                                 "ror.w #8,%%d1\n\tswap %%d1\n\tror.w #8,%%d1\n\t"
                                 "movem.l %%d0-%%d1,(%1)"
                                 : : "a"(src), "a"(dst) : "d0", "d1", "memory");
            break;
        }
        for (i = 0; i < count; i++, src += src_stride, dst += dst_stride) {
            const ULONG *s = (const ULONG *)src;
            ULONG *d = (ULONG *)dst;
            for (k = 0; k < n; k++)
                d[k] = old_le32(s[k]);
        }
        break;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT:
        for (i = 0; i < count; i++, src += src_stride, dst += dst_stride)
            for (k = 0; k < n; k++) {
                dst[k * 2] = src[k * 2 + 1];
                dst[k * 2 + 1] = src[k * 2];
            }
        break;
    default: /* bytes: no swap */
        if (n == 4 && src_stride == 4 && dst_stride == 4) { /* packed colours: movem (memcpy) */
            memcpy(dst, src, count * 4);
            break;
        }
        if (n == 4) { /* colours: one word each, no memcpy call */
            for (i = 0; i < count; i++, src += src_stride, dst += dst_stride)
                *(ULONG *)dst = *(const ULONG *)src;
            break;
        }
        for (i = 0; i < count; i++, src += src_stride, dst += dst_stride)
            memcpy(dst, src, (ULONG)n);
        break;
    }
}

static __attribute__((noinline)) void new_convert_elems(UBYTE *dst, ULONG dst_stride, const UBYTE *src,
                                                        ULONG src_stride, ULONG count, GLint n, GLenum type)
{
    ogles2_convert_elems(dst, dst_stride, src, src_stride, count, n, type);
}

/* 16-bit indices: v3d/draw_v3d.c's loop then (vc4/draw_vc4.c's was as this one, a halfword at a time) */
static __attribute__((noinline)) void old_indices16(UBYTE *ib, const UWORD *in, ULONG n, ULONG min)
{
    ULONG k;
    for (k = 0; k < n; k++) {
        UWORD x = (UWORD)(in[k] - min);
        ib[2 * k] = (UBYTE)x;
        ib[2 * k + 1] = (UBYTE)(x >> 8);
    }
}

static const struct { const char *name; GLenum type; int n, in, out, used; } fm[] = {
    {"float1", GL_FLOAT, 1, 4, 4, 4},           {"float2", GL_FLOAT, 2, 8, 8, 8},
    {"float3", GL_FLOAT, 3, 12, 12, 12},        {"float4", GL_FLOAT, 4, 16, 16, 16},
    {"fixed3", GL_FIXED, 3, 12, 12, 12},        {"short1", GL_SHORT, 1, 2, 4, 2},
    {"short2", GL_UNSIGNED_SHORT, 2, 4, 4, 4},  {"short3", GL_SHORT, 3, 6, 8, 6},
    {"short4", GL_SHORT, 4, 8, 8, 8},           {"byte1", GL_BYTE, 1, 1, 4, 1},
    {"byte2", GL_UNSIGNED_BYTE, 2, 2, 4, 2},    {"byte3", GL_UNSIGNED_BYTE, 3, 3, 4, 3},
    {"byte4", GL_UNSIGNED_BYTE, 4, 4, 4, 4}};
#define NFM (int)(sizeof(fm) / sizeof(fm[0]))
#define COUNT 1000
#define BYTES (COUNT * 40 + 64)

int main(void)
{
    static const int gap[] = {0, 1, 2, 4, 6, 26};
    UBYTE *src = AllocVec(BYTES, MEMF_FAST), *a = AllocVec(BYTES, MEMF_FAST), *b = AllocVec(BYTES, MEMF_FAST);
    ULONG i, c, x, bad = 0, done = 0;
    int f, g, off, r, w, rc = 20;
    if (!src || !a || !b || OpenDevice((STRPTR)TIMERNAME, UNIT_ECLOCK, (struct IORequest *)&tr, 0)) {
        printf("no memory or timer\n");
        return 20;
    }
    TimerBase = tr.tr_node.io_Device;
    {
        struct EClockVal e;
        efreq = ReadEClock(&e);
    }
    for (x = 12345, i = 0; i < BYTES; i++)
        src[i] = (UBYTE)((x = x * 1103515245UL + 12345UL) >> 16);
    for (f = 0; f < NFM; f++)
        for (g = 0; g < 6; g++)
            for (off = 0; off < 4; off++)
                for (c = 0; c < 40; c++) {
                    ULONG st = (ULONG)(fm[f].in + gap[g]), k, out = (ULONG)fm[f].out;
                    memset(a, 0xA5, 40 * 16 + 16);
                    memset(b, 0xA5, 40 * 16 + 16);
                    old_convert_elems(a, out, src + off, st, c, fm[f].n, fm[f].type);
                    new_convert_elems(b, out, src + off, st, c, fm[f].n, fm[f].type);
                    for (i = 0; i < c; i++)
                        for (k = 0; k < (ULONG)fm[f].used; k++)
                            if (a[i * out + k] != b[i * out + k] && ++bad <= 8)
                                printf("     %s stride %lu at %d, element %lu of %lu, byte %lu: %02x, not %02x\n",
                                       fm[f].name, (unsigned long)st, off, (unsigned long)i, (unsigned long)c,
                                       (unsigned long)k, b[i * out + k], a[i * out + k]);
                    /* nothing written after the last element's own long words */
                    for (i = c * out; i < 40 * 16 + 16; i++)
                        if (b[i] != 0xA5 && ++bad <= 8)
                            printf("     %s: byte %lu written, past %lu elements\n", fm[f].name, (unsigned long)i,
                                   (unsigned long)c);
                    done++;
                }
    printf("%s: %lu conversions as the old ones\n", bad ? "FAIL" : "PASS", (unsigned long)done);
    /* The indices: at each even address, 0 to 70 of them, less a smallest one */
    for (bad = 0, done = 0, g = 0; g < 4; g++)
        for (off = 0; off < 4; off += 2)
            for (c = 0; c < 71; c++) {
                static const ULONG base[] = {0, 1, 0x1234, 0xFFFE};
                UWORD *in = (UWORD *)(src + 32 + off);
                ULONG *in4 = (ULONG *)(src + 1024 + off);
                for (i = 0; i < c; i++) {
                    in[i] = (UWORD)(base[g] + ((x = x * 1103515245UL + 12345UL) >> 16) % (0x10000UL - base[g]));
                    in4[i] = base[g] + (x >> 4);
                }
                memset(a, 0xA5, 512);
                memset(b, 0xA5, 512);
                old_indices16(a, in, c, base[g]);
                ogles2_swap_indices16((UWORD *)b, in, c, base[g]);
                if (memcmp(a, b, 512) && ++bad <= 8)
                    printf("     %lu 16-bit indices less %lu differ\n", (unsigned long)c, (unsigned long)base[g]);
                for (i = 0; i < c; i++)
                    ((ULONG *)a)[i] = old_le32(in4[i] - base[g]);
                ogles2_swap_indices32((ULONG *)b, in4, c, base[g]);
                if (memcmp(a, b, 512) && ++bad <= 8)
                    printf("     %lu 32-bit indices less %lu differ\n", (unsigned long)c, (unsigned long)base[g]);
                done += 2;
            }
    printf("%s: %lu runs of indices as the old ones\n", bad ? "FAIL" : "PASS", (unsigned long)done);
    printf("ns a call, old / new: packed and 32 bytes apart, of 4, 24, 64 and 1000 elements\n");
    for (f = 0; f < NFM; f++)
        for (g = 0; g < 2; g++) {
            ULONG st = g ? 32 : (ULONG)fm[f].in;
            printf("CONV %-7s %2lu", fm[f].name, (unsigned long)st);
            for (off = 0; off < 4; off++) {
                static const int cnt[4] = {4, 24, 64, COUNT};
                static const int calls[4] = {1500, 700, 300, 30};
                int n = calls[off];
                double t[2] = {1e9, 1e9}, t0;
                for (r = 0; r < 12; r++) /* the best of 12, in turn */
                    for (w = 0; w < 2; w++) {
                        t0 = now_us();
                        for (i = 0; i < (ULONG)n; i++)
                            (w ? new_convert_elems : old_convert_elems)(a, (ULONG)fm[f].out, src, st, (ULONG)cnt[off],
                                                                        fm[f].n, fm[f].type);
                        t0 = now_us() - t0;
                        if (t0 < t[w])
                            t[w] = t0;
                    }
                printf(" %6ld /%6ld", (long)(t[0] * 1000 / n), (long)(t[1] * 1000 / n));
            }
            printf("\n");
        }
    printf("INDEX 16-bit ");
    for (off = 0; off < 4; off++) {
        static const int cnt[4] = {6, 36, 300, 3000};
        double t[2] = {1e9, 1e9}, t0;
        for (r = 0; r < 12; r++)
            for (w = 0; w < 2; w++) {
                t0 = now_us();
                for (i = 0; i < 100; i++)
                    if (w)
                        ogles2_swap_indices16((UWORD *)a, (const UWORD *)src, (ULONG)cnt[off], 0);
                    else
                        old_indices16(a, (const UWORD *)src, (ULONG)cnt[off], 0);
                t0 = now_us() - t0;
                if (t0 < t[w])
                    t[w] = t0;
            }
        printf(" %d: %6ld /%6ld", cnt[off], (long)(t[0] * 10), (long)(t[1] * 10));
    }
    printf("\n");
    rc = 0;
    printf("DONE\n");
    CloseDevice((struct IORequest *)&tr);
    FreeVec(src);
    FreeVec(a);
    FreeVec(b);
    return rc;
}
