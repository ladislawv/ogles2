/* convert.c: vertices and indices into the GPU's byte order. */
#ifndef OGLES2_CONVERT_H
#define OGLES2_CONVERT_H
#include <exec/types.h>
#include <GLES2/gl2.h>

/* Register r's four bytes in the other order; each of its halves' two */
#define SWAP_LONG(r)   "ror.w #8,%%" r "\n\tswap %%" r "\n\tror.w #8,%%" r "\n\t"
#define SWAP_HALVES(r) "ror.w #8,%%" r "\n\tswap %%" r "\n\tror.w #8,%%" r "\n\tswap %%" r "\n\t"
#define SWAP4 SWAP_LONG("d0") SWAP_LONG("d1") SWAP_LONG("d2") SWAP_LONG("d3")

/* `count` elements of `n` components of `type` into the GPU's byte order,
 * GL_FIXED as the 32-bit words they are (the Pi 3's: vc4/draw_vc4.c) */
void ogles2_convert_elems(UBYTE *dst, ULONG dst_stride, const UBYTE *src, ULONG src_stride, ULONG count, GLint n,
                          GLenum type);
/* n long words of two 16-bit values each */
void ogles2_swap_halves(ULONG *d, const ULONG *s, ULONG n);
/* n indices less `base`, which is none's above */
void ogles2_swap_indices32(ULONG *d, const ULONG *s, ULONG n, ULONG base);
void ogles2_swap_indices16(UWORD *d, const UWORD *s, ULONG n, ULONG base);
#endif
