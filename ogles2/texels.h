/* texels.c: rows of texels between the application's types, the RAM copies
 * (RGBA bytes, RGBA floats, depth words) and what the GPUs store. */
#ifndef OGLES2_TEXELS_H
#define OGLES2_TEXELS_H
#include <exec/types.h>
#include <GLES2/gl2.h>
#ifndef GL_HALF_FLOAT_OES
#define GL_HALF_FLOAT_OES 0x8D61
#endif

/* How stored channels stand for RGBA */
#define TEXELS_ALPHA 1 /* the one channel is alpha, not luminance */
#define TEXELS_ONE   2 /* four channels stored, alpha read as 1 */

/* A float as a half, rounded to the nearest (ties away from zero) */
UWORD ogles2_float_to_half(GLfloat f);

/* n texels of `format` in GL_FLOAT or GL_HALF_FLOAT_OES into RGBA floats:
 * luminance (L, L, L, 1), alpha (0, 0, 0, A) */
void ogles2_texels_float(ULONG *d, const UBYTE *s, GLenum format, GLenum type, ULONG n);
/* Depth values of `type` into depth words */
void ogles2_texels_depth(ULONG *d, const UBYTE *s, GLenum type, ULONG n);

/* n RGBA floats into the GPU's floats, 32-bit ones or halves: 1 channel (red,
 * or alpha), 2 (red and alpha), 4 */
void ogles2_texels_store_floats(UBYTE *d, const ULONG *s, int channels, int mode, ULONG n);
void ogles2_texels_store_halves(UBYTE *d, const ULONG *s, int channels, int mode, ULONG n);
/* One channel of n RGBA floats into halves without a sign (the Pi 3's planes,
 * vc4/texture_vc4.c): the values from 0 up, or the negative ones' amounts,
 * zero for the others */
void ogles2_texels_store_plane(UBYTE *d, const ULONG *s, BOOL negative, ULONG n);
/* One of n floats is below 0 */
BOOL ogles2_texels_below(const ULONG *s, ULONG n);
/* Depth words into 16-bit ones; 32-bit ones: convert.c's ogles2_swap_indices32 */
void ogles2_texels_store_depth16(UBYTE *d, const ULONG *s, ULONG n);

/* And back: n texels of four halves into RGBA floats, 16-bit depth into words */
void ogles2_texels_load_halves(ULONG *d, const UBYTE *s, ULONG n);
void ogles2_texels_load_depth16(ULONG *d, const UBYTE *s, ULONG n);
/* The Pi 4's stored texels into RGBA bytes; `stored`: GL_UNSIGNED_SHORT_5_6_5,
 * _4_4_4_4, _5_5_5_1, GL_LUMINANCE (one byte), GL_LUMINANCE_ALPHA, GL_RGBA */
void ogles2_texels_load_bytes(ULONG *d, const UBYTE *s, GLenum stored, int mode, ULONG n);
/* n RGBA floats as RGBA bytes, clamped to 0..1 and rounded */
void ogles2_texels_float_bytes(ULONG *d, const ULONG *s, int mode, ULONG n);

/* The three 16-bit packings, shared by both backends (their bits are GL's on
 * both GPUs: red in the top bits; little-endian words): n RGBA8 texels of
 * the RAM copy (a long each, R in the top byte) into `type`'s packing
 * (GL_UNSIGNED_SHORT_5_6_5, _4_4_4_4 or _5_5_5_1), two texels a long store
 * where `d` allows; and n 16-bit words from the 68k's order into the GPU's,
 * two a long. */
void ogles2_pack16(GLenum type, const UBYTE *s, UBYTE *d, ULONG n);
void ogles2_swap16(const UBYTE *s, UBYTE *d, ULONG n);
#endif
