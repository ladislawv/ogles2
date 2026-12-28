/*
 * Vertex arrays into the GPU's byte order (ogles2_convert_elems: both
 * backends' client arrays and streams at each draw, buffer.c's copies of
 * static buffers) and indices (ogles2_swap_indices16 and 32: rebased, at
 * each draw; ogles2_swap_halves: buffer.c's kept copies).
 * tests/perf/convbench.c includes this file: it times them and compares every
 * result with the loops they replaced (2026-12-28). A file of their own also
 * because GCC counts an asm's lines as instructions: in a draw's file these
 * loops use up its inlining (ogles3, 2026-12-23).
 *
 * Emu68 runs a memory access as dearly as several register operations, and a
 * taken or tested branch too: an element is read and written whole (movem),
 * its bytes swapped in registers, and the loops are written out by hand:
 * GCC's own unrolling spent up to seven compares and branches a call on the
 * elements left over, and swapped 16-bit values in memory.
 *
 * What an element leaves of its last long word (dst_stride is a whole number
 * of them) gets whatever is there: the GPU does not read it. The last
 * element is read to its own end only: the memory after it may not be the
 * array's.
 */
#include "convert.h"

/* `count` elements, each moved from (%0) to (%1) by V, src_stride and
 * dst_stride apart; V's registers after it. dst, src and count are used up.
 * Eight a pass (a pass's end costs about 6 ns), then four, then the rest. */
#define CONV_NEXT "adda.l %3,%0\n\tadda.l %4,%1\n\t"
#define CONV_4(V) V CONV_NEXT V CONV_NEXT V CONV_NEXT V CONV_NEXT
#define CONV_LOOP(n, V, ...)                                                                            \
    __asm__ volatile("1:\n\t" V "subq.l #1,%2\n\tjbne 1b"                                               \
                     : "+a"(src), "+a"(dst), "+d"(n)                                                    \
                     : "r"(src_stride), "r"(dst_stride) : __VA_ARGS__, "cc", "memory")
#define CONV_ELEMENTS(V, ...)                                                                           \
    do {                                                                                                \
        ULONG eights = count >> 3;                                                                      \
        if (eights)                                                                                     \
            CONV_LOOP(eights, CONV_4(V) CONV_4(V), __VA_ARGS__);                                        \
        if (count & 4)                                                                                  \
            __asm__ volatile(CONV_4(V) : "+a"(src), "+a"(dst), "+d"(count)                              \
                             : "r"(src_stride), "r"(dst_stride) : __VA_ARGS__, "cc", "memory");         \
        count &= 3;                                                                                     \
        if (count)                                                                                      \
            CONV_LOOP(count, V CONV_NEXT, __VA_ARGS__);                                                 \
    } while (0)

/* n long words from s to d, each four registers' worth swapped by S: 32 a
 * pass, then four; n & 3 are left */
#define CONV_4LONGS(S, to) "movem.l (%0)+,%%d0-%%d3\n\t" S "movem.l %%d0-%%d3,(" to "%1)\n\t"
#define CONV_LONGS(S)                                                                                   \
    do {                                                                                                \
        ULONG q = n >> 5;                                                                               \
        if (q)                                                                                          \
            __asm__ volatile("1:\n\t" CONV_4LONGS(S, "") CONV_4LONGS(S, "16,") CONV_4LONGS(S, "32,")     \
                             CONV_4LONGS(S, "48,") CONV_4LONGS(S, "64,") CONV_4LONGS(S, "80,")          \
                             CONV_4LONGS(S, "96,") CONV_4LONGS(S, "112,")                               \
                             "lea (128,%1),%1\n\tsubq.l #1,%2\n\tjbne 1b"                               \
                             : "+a"(s), "+a"(d), "+d"(q) : : "d0", "d1", "d2", "d3", "cc", "memory");   \
        q = n >> 2 & 7;                                                                                 \
        if (q)                                                                                          \
            __asm__ volatile("1:\n\t" CONV_4LONGS(S, "") "lea (16,%1),%1\n\tsubq.l #1,%2\n\tjbne 1b"    \
                             : "+a"(s), "+a"(d), "+d"(q) : : "d0", "d1", "d2", "d3", "cc", "memory");   \
        n &= 3;                                                                                         \
    } while (0)

/* n long words in the other byte order */
static inline void swap_longs(ULONG *d, const ULONG *s, ULONG n)
{
    CONV_LONGS(SWAP4);
    if (n)
        __asm__ volatile("1:\n\tmove.l (%0)+,%%d0\n\t" SWAP_LONG("d0") "move.l %%d0,(%1)+\n\tsubq.l #1,%2\n\tjbne 1b"
                         : "+a"(s), "+a"(d), "+d"(n) : : "d0", "cc", "memory");
}

/* n long words as they are (memcpy: 160 ns a call more) */
static inline void copy_longs(ULONG *d, const ULONG *s, ULONG n)
{
    CONV_LONGS("");
    if (n)
        __asm__ volatile("1:\n\tmove.l (%0)+,(%1)+\n\tsubq.l #1,%2\n\tjbne 1b"
                         : "+a"(s), "+a"(d), "+d"(n) : : "cc", "memory");
}

/* n long words of two 16-bit values each */
void ogles2_swap_halves(ULONG *d, const ULONG *s, ULONG n)
{
    CONV_LONGS(SWAP_HALVES("d0") SWAP_HALVES("d1") SWAP_HALVES("d2") SWAP_HALVES("d3"));
    if (n)
        __asm__ volatile("1:\n\tmove.l (%0)+,%%d0\n\t" SWAP_HALVES("d0") "move.l %%d0,(%1)+\n\tsubq.l #1,%2\n\tjbne 1b"
                         : "+a"(s), "+a"(d), "+d"(n) : : "d0", "cc", "memory");
}

/* `count` elements of `n` components of `type` into the GPU's byte order */
void ogles2_convert_elems(UBYTE *dst, ULONG dst_stride, const UBYTE *src, ULONG src_stride, ULONG count, GLint n,
                          GLenum type)
{
    if (!count)
        return;
    if (type == GL_FLOAT)
        goto longs;
    switch (type) {
    case GL_FIXED:
    longs:
        /* Word loads straight from the array (the 68020 reads any address;
         * -fno-strict-aliasing): the copy is most of a draw's CPU time. */
        if (src_stride == (ULONG)n * 4 && dst_stride == src_stride)
            swap_longs((ULONG *)dst, (const ULONG *)src, count * (ULONG)n);
        else if (n == 3) /* strided: a position in a 4-float slot, interleaved arrays */
            CONV_ELEMENTS("movem.l (%0),%%d0-%%d2\n\t" SWAP_LONG("d0") SWAP_LONG("d1") SWAP_LONG("d2")
                          "movem.l %%d0-%%d2,(%1)\n\t", "d0", "d1", "d2");
        else if (n == 2)
            CONV_ELEMENTS("movem.l (%0),%%d0-%%d1\n\t" SWAP_LONG("d0") SWAP_LONG("d1") "movem.l %%d0-%%d1,(%1)\n\t",
                          "d0", "d1");
        else if (n == 4)
            CONV_ELEMENTS("movem.l (%0),%%d0-%%d3\n\t" SWAP4 "movem.l %%d0-%%d3,(%1)\n\t", "d0", "d1", "d2", "d3");
        else
            CONV_ELEMENTS("move.l (%0),%%d0\n\t" SWAP_LONG("d0") "move.l %%d0,(%1)\n\t", "d0");
        return;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT:
        if (src_stride == dst_stride && src_stride == (ULONG)n * 2) { /* packed: 2 or 4 */
            ogles2_swap_halves((ULONG *)dst, (const ULONG *)src, count * (ULONG)n / 2);
        } else if (n == 2) {
            CONV_ELEMENTS("move.l (%0),%%d0\n\t" SWAP_HALVES("d0") "move.l %%d0,(%1)\n\t", "d0");
        } else if (n == 1) {
            CONV_ELEMENTS("move.w (%0),%%d0\n\tror.w #8,%%d0\n\tmove.w %%d0,(%1)\n\t", "d0");
        } else {
            if (n == 3) /* with the two bytes after them: not the last element */
                count--;
            CONV_ELEMENTS("movem.l (%0),%%d0-%%d1\n\t" SWAP_HALVES("d0") SWAP_HALVES("d1") "movem.l %%d0-%%d1,(%1)\n\t",
                          "d0", "d1");
            if (n == 3)
                __asm__ volatile("move.l (%0),%%d0\n\tmove.w 4(%0),%%d1\n\t" SWAP_HALVES("d0") "ror.w #8,%%d1\n\t"
                                 "move.l %%d0,(%1)\n\tmove.w %%d1,4(%1)"
                                 : : "a"(src), "a"(dst) : "d0", "d1", "cc", "memory");
        }
        return;
    default: /* bytes: no swap */
        if (n == 4) {
            if (src_stride == 4 && dst_stride == 4) /* packed colours */
                copy_longs((ULONG *)dst, (const ULONG *)src, count);
            else /* colours: one word each */
                CONV_ELEMENTS("move.l (%0),(%1)\n\t", "d0");
        } else if (n == 3) { /* with the byte after them: not the last */
            count--;
            CONV_ELEMENTS("move.l (%0),(%1)\n\t", "d0");
            *(UWORD *)dst = *(const UWORD *)src;
            dst[2] = src[2];
        } else if (n == 2) {
            CONV_ELEMENTS("move.w (%0),(%1)\n\t", "d0");
        } else {
            CONV_ELEMENTS("move.b (%0),(%1)\n\t", "d0");
        }
        return;
    }
}

/* n 32-bit indices less `base`, in the other byte order */
void ogles2_swap_indices32(ULONG *d, const ULONG *s, ULONG n, ULONG base)
{
    ULONG q;
    for (q = n >> 2; q; q--)
        __asm__ volatile("movem.l (%0)+,%%d0-%%d3\n\t"
                         "sub.l %2,%%d0\n\tsub.l %2,%%d1\n\tsub.l %2,%%d2\n\tsub.l %2,%%d3\n\t" SWAP4
                         "movem.l %%d0-%%d3,(%1)\n\t"
                         "lea (16,%1),%1"
                         : "+a"(s), "+a"(d) : "r"(base) : "d0", "d1", "d2", "d3", "cc", "memory");
    n &= 3;
    if (n)
        __asm__ volatile("1:\n\tmove.l (%0)+,%%d0\n\tsub.l %3,%%d0\n\t" SWAP_LONG("d0")
                         "move.l %%d0,(%1)+\n\tsubq.l #1,%2\n\tjbne 1b"
                         : "+a"(s), "+a"(d), "+d"(n) : "r"(base) : "d0", "cc", "memory");
}

/* n 16-bit indices less `base`, none of them smaller, in the other byte
 * order: two a long word, both rebased by one subtraction (the low one never
 * borrows from the high), the source read at any even address. */
#define IDX_HALVES(r) "sub.l %2,%%" r "\n\t" SWAP_HALVES(r)
void ogles2_swap_indices16(UWORD *d, const UWORD *s, ULONG n, ULONG base)
{
    ULONG q, both = base * 0x10001UL;
    for (q = n >> 3; q; q--)
        __asm__ volatile("movem.l (%0)+,%%d0-%%d3\n\t"
                         IDX_HALVES("d0") IDX_HALVES("d1") IDX_HALVES("d2") IDX_HALVES("d3")
                         "movem.l %%d0-%%d3,(%1)\n\t"
                         "lea (16,%1),%1"
                         : "+a"(s), "+a"(d) : "r"(both) : "d0", "d1", "d2", "d3", "cc", "memory");
    n &= 7;
    if (n)
        __asm__ volatile("1:\n\tmove.w (%0)+,%%d0\n\tsub.w %3,%%d0\n\tror.w #8,%%d0\n\t"
                         "move.w %%d0,(%1)+\n\tsubq.l #1,%2\n\tjbne 1b"
                         : "+a"(s), "+a"(d), "+d"(n) : "r"(base) : "d0", "cc", "memory");
}
