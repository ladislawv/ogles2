/*
 * S3TC block decoding (s3tc.h), from the formats' definition: two 5:6:5
 * colours and 2-bit indices (a third and fourth colour between them, or for
 * DXT1 with the first colour not above the second, their mean and black or
 * clear); DXT3 adds 4-bit alpha a texel, DXT5 two alpha values and 3-bit
 * indices (six or four steps between them, then 0 and 255). The steps are
 * integer divisions of the expanded 8-bit values, as Mesa's decoder rounds
 * them (tests/pi3/s3tc: equal to it texel for texel).
 *
 * MIT licence (LICENSE).
 */
#include <string.h>
#include "s3tc.h"

/* 5:6:5 to 8 bits a channel, the top bits repeated */
static void expand565(unsigned c, unsigned rgb[3])
{
    rgb[0] = ((c >> 8) & 0xf8) | ((c >> 13) & 7);
    rgb[1] = ((c >> 3) & 0xfc) | ((c >> 9) & 3);
    rgb[2] = ((c << 3) & 0xf8) | ((c >> 2) & 7);
}

/* The colour part (8 bytes): four colours (with alpha), each texel's index,
 * a row of them a byte. */
static void colours(const unsigned char *b, int four, int clear3, unsigned char *out, unsigned stride)
{
    unsigned c0 = b[0] | (unsigned)b[1] << 8, c1 = b[2] | (unsigned)b[3] << 8, e0[3], e1[3], v;
    unsigned char pal[4][4];
    int k;
    expand565(c0, e0);
    expand565(c1, e1);
    for (k = 0; k < 3; k++) {
        pal[0][k] = (unsigned char)e0[k];
        pal[1][k] = (unsigned char)e1[k];
        if (four || c0 > c1) {
            pal[2][k] = (unsigned char)((2 * e0[k] + e1[k]) / 3);
            pal[3][k] = (unsigned char)((e0[k] + 2 * e1[k]) / 3);
        } else {
            pal[2][k] = (unsigned char)((e0[k] + e1[k]) / 2);
            pal[3][k] = 0;
        }
    }
    pal[0][3] = pal[1][3] = pal[2][3] = 255;
    pal[3][3] = !four && c0 <= c1 && clear3 ? 0 : 255;
    for (k = 4; k < 8; k++, out += stride) {
        v = b[k];
        memcpy(out, pal[v & 3], 4); /* a long each */
        memcpy(out + 4, pal[v >> 2 & 3], 4);
        memcpy(out + 8, pal[v >> 4 & 3], 4);
        memcpy(out + 12, pal[v >> 6], 4);
    }
}

void vc4_s3tc_block(const unsigned char *b, int type, unsigned char *out, unsigned stride)
{
    unsigned a0, a1, v, k, j;
    unsigned char pal[8];
    if (type == VC4_S3TC_DXT1_RGB || type == VC4_S3TC_DXT1_RGBA) {
        colours(b, 0, type == VC4_S3TC_DXT1_RGBA, out, stride);
        return;
    }
    colours(b + 8, 1, 0, out, stride);
    out += 3; /* the alphas */
    if (type == VC4_S3TC_DXT3) { /* 4 bits a texel, a row 2 bytes */
        for (k = 0; k < 8; k += 2, out += stride) {
            out[0] = (unsigned char)((b[k] & 15) * 17);
            out[4] = (unsigned char)((b[k] >> 4) * 17);
            out[8] = (unsigned char)((b[k + 1] & 15) * 17);
            out[12] = (unsigned char)((b[k + 1] >> 4) * 17);
        }
        return;
    }
    a0 = b[0];
    a1 = b[1];
    pal[0] = (unsigned char)a0;
    pal[1] = (unsigned char)a1;
    if (a0 > a1) {
        for (k = 2; k < 8; k++)
            pal[k] = (unsigned char)((a0 * (8 - k) + a1 * (k - 1)) / 7);
    } else {
        for (k = 2; k < 6; k++)
            pal[k] = (unsigned char)((a0 * (6 - k) + a1 * (k - 1)) / 5);
        pal[6] = 0;
        pal[7] = 255;
    }
    for (k = 2; k < 8; k += 3) { /* 3 bits a texel, two rows 24 bits, little-endian */
        v = b[k] | (unsigned)b[k + 1] << 8 | (unsigned)b[k + 2] << 16;
        for (j = 0; j < 2; j++, out += stride, v >>= 12) {
            out[0] = pal[v & 7];
            out[4] = pal[v >> 3 & 7];
            out[8] = pal[v >> 6 & 7];
            out[12] = pal[v >> 9 & 7];
        }
    }
}
