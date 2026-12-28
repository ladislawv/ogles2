/*
 * vc4core's texture layouts (docs/PI3_PLAN.md §3.1), after Mesa's vc4
 * (MIT: vc4_tiling.c's description and t_utile_address, vc4_resource.c's
 * vc4_setup_slices), written for vc4core.
 *
 * A level is made of utiles of 64 bytes (4x4 pixels at 4 bytes a texel; 8x8
 * at 1, 8x4 at 2, 2x4 at 8), its pixels in raster order. LT: the utiles in
 * raster order. T: 4 KB tiles of 2x2 subtiles of 1 KB (4x4 utiles each, in
 * raster order); on even rows of tiles the subtiles go (BL, TL, TR, BR), on
 * odd rows (TR, BR, BL, TL), and odd rows of tiles run right to left. The
 * TMU takes a level as LT when it is at most 4 utiles wide or high, as T
 * otherwise; so the miptree is laid out by that rule, from the smallest
 * level up, then shifted so that level 0 starts on a page (P0 holds its
 * address in 4 KB units).
 *
 * MIT licence (LICENSE).
 */
#include <string.h>
#include "vc4core.h"

uint32_t vc4_utile_width(uint32_t cpp)
{
    return cpp == 1 || cpp == 2 ? 8 : cpp == 4 ? 4 : 2;
}

uint32_t vc4_utile_height(uint32_t cpp)
{
    return cpp == 1 ? 8 : 4;
}

int vc4_size_is_lt(uint32_t w, uint32_t h, uint32_t cpp)
{
    return w <= 4 * vc4_utile_width(cpp) || h <= 4 * vc4_utile_height(cpp);
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static uint32_t pot(uint32_t v)
{
    uint32_t p = 1;
    while (p < v)
        p <<= 1;
    return p;
}

void vc4_texture_layout(struct vc4_texture_layout *t, uint32_t w, uint32_t h, uint32_t cpp, uint32_t levels,
                        int faces)
{
    uint32_t uw = vc4_utile_width(cpp), uh = vc4_utile_height(cpp);
    uint32_t pw = pot(w), ph = pot(h), offset = 0, shift;
    int i;
    t->width = w;
    t->height = h;
    t->cpp = cpp;
    t->levels = levels;
    for (i = (int)levels - 1; i >= 0; i--) {
        struct vc4_level *l = &t->level[i];
        uint32_t lw = i ? (pw >> i ? pw >> i : 1) : w, lh = i ? (ph >> i ? ph >> i : 1) : h;
        l->width = lw;
        l->height = lh;
        if (vc4_size_is_lt(lw, lh, cpp)) {
            l->tiling = VC4_TILING_LT;
            lw = align_up(lw, uw);
            lh = align_up(lh, uh);
        } else {
            l->tiling = VC4_TILING_T;
            lw = align_up(lw, 8 * uw);
            lh = align_up(lh, 8 * uh);
        }
        l->offset = offset;
        l->stride = lw * cpp;
        l->padded_height = lh;
        offset += lh * l->stride;
    }
    shift = align_up(t->level[0].offset, 4096) - t->level[0].offset;
    for (i = 0; i < (int)levels; i++)
        t->level[i].offset += shift;
    /* each face a whole miptree at a page-aligned offset from the first */
    t->face_stride = align_up(offset + shift, 4096);
    t->size = t->face_stride * (uint32_t)(faces > 1 ? faces : 1);
}

/* Mesa's t_utile_address: the 1 KB subtile of utile (ux, uy) (both multiples
 * of 4) in a T image utile_stride utiles wide. */
static uint32_t t_subtile(uint32_t ux, uint32_t uy, uint32_t utile_stride)
{
    static const uint32_t odd_map[4] = {2, 1, 3, 0}, even_map[4] = {0, 3, 1, 2};
    uint32_t tile_stride = utile_stride >> 3, tx = ux >> 3, ty = uy >> 3;
    uint32_t s = (((uy >> 2) & 1) << 1) + ((ux >> 2) & 1);
    if (ty & 1)
        tx = tile_stride - tx - 1;
    return 4096 * (ty * tile_stride + tx) + 1024 * ((ty & 1) ? odd_map[s] : even_map[s]);
}

uint32_t vc4_texel_offset(const struct vc4_level *l, uint32_t cpp, uint32_t x, uint32_t y)
{
    uint32_t uw = vc4_utile_width(cpp), uh = vc4_utile_height(cpp);
    uint32_t ux = x / uw, uy = y / uh, in = (y % uh) * uw * cpp + (x % uw) * cpp;
    uint32_t utile_stride = l->stride / cpp / uw;
    if (l->tiling == VC4_TILING_RASTER)
        return y * l->stride + x * cpp;
    if (l->tiling == VC4_TILING_LT)
        return (uy * utile_stride + ux) * 64 + in;
    return t_subtile(ux & ~3u, uy & ~3u, utile_stride) + ((uy & 3) * 4 + (ux & 3)) * 64 + in;
}

/* A long in RAM at any alignment, its bytes as they are in memory (the
 * compiler makes the access the target allows: one move on the 68020 and x86,
 * bytes on an ARM that needs them). */
struct __attribute__((packed, may_alias)) vc4_u32_any
{
    uint32_t v;
};

/* One texel's bytes between the GPU's copy at g (naturally aligned accesses)
 * and RAM at r, as they are. */
static inline void texel(uint8_t *g, uint8_t *r, uint32_t cpp, int store)
{
    if (cpp >= 4) {
        uint32_t b;
        for (b = 0; b < cpp; b += 4)
            if (store)
                *(volatile uint32_t *)(g + b) = ((const struct vc4_u32_any *)(r + b))->v;
            else
                ((struct vc4_u32_any *)(r + b))->v = *(volatile uint32_t *)(g + b);
    } else if (cpp == 2) {
        uint16_t v;
        if (store) {
            memcpy(&v, r, 2);
            *(volatile uint16_t *)g = v;
        } else {
            v = *(volatile uint16_t *)g;
            memcpy(r, &v, 2);
        }
    } else if (store) {
        *(volatile uint8_t *)g = r[0];
    } else {
        r[0] = *(volatile uint8_t *)g;
    }
}

/* A box of a level between the GPU's copy at img and RAM's rows, a utile at a
 * time: a utile's address once (LT: a row of them lies in one piece; T: four at
 * a time do, a subtile's row), its 64 bytes with naturally aligned 32-bit
 * accesses on the GPU's side (GPU memory may be device memory: no memcpy there),
 * any alignment on RAM's; of a utile the box only partly covers, its texels one
 * by one. 2026-11-19 the store (ogles3's 16-bit upload report: a texel at a time,
 * through vc4_texel_offset, every upload on a GPU without a TFU), 2026-12-28 the
 * load, and the partly covered utiles' addresses once as well. */
static inline __attribute__((always_inline)) void box(uint8_t *img, const struct vc4_level *l, uint32_t cpp,
                                                      uint8_t *ram, uint32_t stride, uint32_t x, uint32_t y, uint32_t w,
                                                      uint32_t h, int store)
{
    uint32_t uw = vc4_utile_width(cpp), uh = vc4_utile_height(cpp), rb = uw * cpp;
    uint32_t us = l->stride / rb, ux, uy, r, i, sub = 0;
    if (l->tiling == VC4_TILING_RASTER) {
        for (r = 0; r < h; r++, ram += stride)
            for (i = 0; i < w; i++)
                texel(img + (y + r) * l->stride + (x + i) * cpp, ram + i * cpp, cpp, store);
        return;
    }
    for (uy = y / uh; uy * uh < y + h; uy++) {
        uint32_t r0 = uy * uh < y ? y - uy * uh : 0, r1 = (uy + 1) * uh > y + h ? y + h - uy * uh : uh;
        uint8_t *rr = ram + (uy * uh + r0 - y) * stride; /* the box's first row in these utiles, texel x */
        int lt = l->tiling == VC4_TILING_LT, first = 1;
        for (ux = x / uw; ux * uw < x + w; ux++, first = 0) {
            uint32_t c0 = ux * uw < x ? x - ux * uw : 0, c1 = (ux + 1) * uw > x + w ? x + w - ux * uw : uw;
            uint8_t *g, *p = rr + (ux * uw + c0 - x) * cpp;
            if (!lt && (first || !(ux & 3)))
                sub = t_subtile(ux & ~3u, uy & ~3u, us);
            g = img + (lt ? (uy * us + ux) * 64 : sub + ((uy & 3) * 4 + (ux & 3)) * 64);
            if (c1 - c0 == uw && r1 - r0 == uh) {
                volatile uint32_t *v = (volatile uint32_t *)g;
                if (rb == 16) {
                    for (r = 0; r < 4; r++, v += 4, p += stride) {
                        struct vc4_u32_any *q = (struct vc4_u32_any *)p;
                        if (store) {
                            v[0] = q[0].v;
                            v[1] = q[1].v;
                            v[2] = q[2].v;
                            v[3] = q[3].v;
                        } else {
                            q[0].v = v[0];
                            q[1].v = v[1];
                            q[2].v = v[2];
                            q[3].v = v[3];
                        }
                    }
                } else {
                    for (r = 0; r < 8; r++, v += 2, p += stride) {
                        struct vc4_u32_any *q = (struct vc4_u32_any *)p;
                        if (store) {
                            v[0] = q[0].v;
                            v[1] = q[1].v;
                        } else {
                            q[0].v = v[0];
                            q[1].v = v[1];
                        }
                    }
                }
                continue;
            }
            g += r0 * rb + c0 * cpp;
            for (r = r0; r < r1; r++, g += rb, p += stride)
                for (i = 0; i < c1 - c0; i++)
                    texel(g + i * cpp, p + i * cpp, cpp, store);
        }
    }
}

void vc4_texture_store_box(uint8_t *base, const struct vc4_texture_layout *t, uint32_t level, uint32_t face,
                           const uint8_t *src, uint32_t src_stride, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    const struct vc4_level *l = &t->level[level];
    box(base + face * t->face_stride + l->offset, l, t->cpp, (uint8_t *)(uintptr_t)src, src_stride, x, y, w, h, 1);
}

void vc4_texture_load_box(const uint8_t *base, const struct vc4_texture_layout *t, uint32_t level, uint32_t face,
                          uint8_t *dst, uint32_t dst_stride, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    const struct vc4_level *l = &t->level[level];
    box((uint8_t *)(uintptr_t)base + face * t->face_stride + l->offset, l, t->cpp, dst, dst_stride, x, y, w, h, 0);
}

void vc4_texture_store(uint8_t *base, const struct vc4_texture_layout *t, uint32_t level, uint32_t face,
                       const uint8_t *src, uint32_t src_stride)
{
    vc4_texture_store_box(base, t, level, face, src, src_stride, 0, 0, t->level[level].width,
                          t->level[level].height);
}
