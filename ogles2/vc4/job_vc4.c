/*
 * The VC4 backend's jobs (ogles2/backend.h, docs/PI3_PLAN.md §5.1, P5):
 * vc4core's job (one binning list, one render list naming every tile) for
 * the default framebuffer or a framebuffer object, in the steps job.c takes
 * (lists, binning, render left running while the CPU builds the next job,
 * its wait). Two jobs a context: one builds while the other renders.
 *
 * The default framebuffer is rendered straight into the display's bitmap.
 * VC4's raster stores have no stride field: a row is the frame's width
 * rounded up to 4 pixels (PI3_PLAN §2, "Raster stores"), so the frame is as
 * wide as the bitmap's row (BytesPerRow / 4, which must be a multiple of
 * 16 bytes), the draws clipped to the visible width; the columns past it
 * are the bitmap's padding and get the clear colour. A bitmap with other
 * rows is not drawn into (the copy from a buffer of our own: left, §10).
 * A bitmap that does not start on 16 bytes (the stores ignore the low 4
 * bits) or lies outside the GPU's memory: the frame goes into a buffer of
 * the context's in the bitmap's layout, copied into it after the render
 * while it is locked (window and bitmap modes, whose renders are waited for
 * at the flush; a screen of our own, whose render runs on, is on 16 bytes
 * in the firmware's framebuffer memory on Emu68, P5 run 1).
 *
 * Depth and stencil: the tile buffer's (Z24S8), cleared at a job's start;
 * kept across a mid-frame flush in a T-format image of the context's (4x
 * MSAA: every sample of every tile, by the full-resolution store and load: a
 * general store keeps one sample a pixel; and the colour's samples the same way,
 * in an image of their own beside the resolved picture). A framebuffer object's depth and stencil images
 * are one Z24S8 image on VC4 (fbo_vc4.c): its depth's, else its stencil's.
 *
 * EXT_draw_buffers (PI3_PLAN §2.1): VC4 has one colour buffer, so a
 * framebuffer object drawing into several attachments is one job a colour
 * attachment over the same draws (draw_vc4.c records each draw in each, with
 * the fragment variant for that output). Every pass starts from the depth and
 * stencil the job started with (cleared or loaded); only the last stores them.
 * The passes but the last are bound to the end inside job_bin, one job on the
 * core at a time, with the same pools; the last is the context's job[build],
 * so what follows (a render left running, its retirement) is any job's.
 *
 * A half-float attachment (EXT_color_buffer_half_float, §2.1) is its pass in
 * the tile buffer's 64-bit mode (target.hdr), stored into the texture's 64-bit
 * image (texture_vc4.c): 64x32 tiles for that pass, whatever the others take.
 *
 * Nothing is logged while a bitmap is locked (job.c): what goes wrong in
 * job_build is logged at job_end, the GPU's errors at job_retire.
 *
 * MIT licence (LICENSE).
 */
#include <exec/memory.h>
#include <proto/exec.h>
#include "../ogles2_internal.h"
#include "../backend.h"
#include "vc4core.h"
#include "vc4_os.h"
#include "vc4_regs.h"
#include "v3d_types.h"
#include "backend_vc4.h"

#define BIN_TIMEOUT_US 2000000u
#define RENDER_TIMEOUT_US 2000000u
#define BIN_WORK_LARGE (1024UL * 1024) /* bin_work's bytes: far over a game's frame (Quake III: 70 KB) */

/* The job on the GPU (one at a time: job.c's take_gpu), and its number. */
static struct vc4_job *running;
static UBYTE running_frame, frames;
/* The same job until its end has been seen (running is 0 as soon as a task
 * waits for it): what ogles2_vc4_render_done asks, from any task. */
static struct vc4_job *volatile unfinished;
/* its frame's copy into the display's bitmap (vc4_ctx's shadow): 0 none */
static ULONG running_copy_to, running_copy_len;
static uint8_t *running_copy_from;
static ULONG errors_logged;
static ULONG overflows_logged;

/* ---- blocks freed after a job ---- */

void ogles2_vc4_defer_free_all(struct vc4_ctx *c, int slot)
{
    struct vc4_defer *d = c->defer[slot], *n;
    c->defer[slot] = 0;
    for (; d; d = n) {
        struct v3d_mem m;
        n = d->next;
        m.size = d->size;
        m.handle = d->handle;
        m.busaddr = d->busaddr;
        m.hostptr = d->hostptr;
        ogles2_mem_free(&m);
        FreeVec(d);
    }
}

/* Into the open job's slot: it renders after any job that may read the
 * block (the one left running, the other slot's, renders first). */
void ogles2_vc4_mem_free_after(struct OGLES2Context *user, struct v3d_mem *m)
{
    struct vc4_ctx *c = VC4_CTX(user);
    struct vc4_defer *d;
    if (!m->size)
        return;
    user->job_retired += (ULONG)m->size;
    if (!c || !(d = AllocVec(sizeof(*d), MEMF_ANY))) {
        /* No list: the render left running finishes first, and the open
         * job (which may name the block) is dropped. */
        if (running)
            ogles2_vc4_wait_render(running_frame);
        if (c) {
            c->bad = TRUE;
            c->why_bad = "out of memory for the list of blocks to free after it";
        }
        ogles2_mem_free(m);
        return;
    }
    d->size = m->size;
    d->handle = m->handle;
    d->busaddr = m->busaddr;
    d->hostptr = m->hostptr;
    d->next = c->defer[c->build];
    c->defer[c->build] = d;
}

/* ---- the job's target ---- */

/* The key's target format and the tile buffer's clear colour for it (the
 * colour packed as the image holds it: Mesa's vc4_clear; RGB565 from the
 * RGBA8 order, the store packs it). */
static ULONG clear_word(const struct OGLES2Context *ctx, UBYTE color_format)
{
    const GLfloat *f = ctx->job_clear_rgba;
    ULONG c[4];
    int k;
    for (k = 0; k < 4; k++)
        c[k] = (ULONG)(f[k] * 255.0f + 0.5f); /* clamped to [0,1] by glClearColor */
    if (color_format == 1) /* B, G, R, A in memory */
        return c[3] << 24 | c[0] << 16 | c[1] << 8 | c[2];
    return c[3] << 24 | c[2] << 16 | c[1] << 8 | c[0];
}

static void surface(const struct OGLES2Surface *s, struct vc4_surface *o)
{
    o->bus = s->addr ? ogles2_vc4_bus(s->addr) : 0;
    o->tiling = s->mem_format;
    o->format = s->format;
}

void ogles2_vc4_job_begin(struct OGLES2Context *ctx, const struct OGLES2Target *tg, BOOL bad)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    struct vc4_target *t = &c->target;
    struct vc4_pools *pools = &c->pools;
    memset(t, 0, sizeof(*t));
    c->has_draws = FALSE;
    c->bin_work = 0;
    c->bad = bad;
    c->why_bad = bad ? "no memory for the framebuffer object's tile pools" : 0;
    c->fbo = ctx->draw_fb != 0;
    c->npass = 1;
    c->pass_att[0] = 0;
    c->slot_extras[c->build] = 0;
    c->stopped = 0;
    c->emitted[0].valid = c->emitted[1].valid = c->emitted[2].valid = c->emitted[3].valid = FALSE;
    if (c->fbo) {
        if (!tg) { /* no pools: dropped at the flush; lists for the context's frame meanwhile */
            t->width = c->w;
            t->height = c->h;
        } else {
            t->width = tg->w;
            t->height = tg->h;
            if (tg->ta_addr) { /* its own pools (fbo_vc4.c's layout) */
                memset(&c->fbo_pools, 0, sizeof(c->fbo_pools));
                c->fbo_pools.tiles_x = (UWORD)((tg->w + 63) / 64);
                c->fbo_pools.tiles_y = (UWORD)((tg->h + tg->tile_h - 1) / tg->tile_h);
                c->fbo_pools.tsda = ogles2_vc4_bus(tg->ts_addr);
                c->fbo_pools.talloc = ogles2_vc4_bus(tg->ta_addr);
                c->fbo_pools.talloc_size = tg->ta_size;
                c->fbo_pools.overflow = c->fbo_pools.talloc + tg->ta_size;
                c->fbo_pools.overflow_size = c->pools.overflow_size;
                c->fbo_pools.overflow_chunks = c->pools.overflow_chunks;
                pools = &c->fbo_pools;
            }
        }
        /* the target's format for the draws' keys: job.c's target has no
         * surfaces yet, so they are looked up here (the flush does again) */
        c->color_format = 0;
        if (tg) {
            struct OGLES2Target full;
            if (ogles2_fbo_target(ctx, ctx->draw_fb, TRUE, &full)) {
                /* the attachments drawn into, a pass each (the top); none:
                 * one pass without colour, for depth and stencil */
                int a, n = 0;
                for (a = 0; a < VC4_PASSES; a++)
                    if (full.colors & (1 << a)) {
                        c->pass_att[n] = (UBYTE)a;
                        c->color_format = full.color[a].ub ? 3 : full.color[a].format == VC4_COLOR_BGR565 ? 2 : 0;
                        c->pass_format[n++] = c->color_format;
                    }
                if (n)
                    c->npass = (UBYTE)n;
            }
        }
    } else {
        /* the bitmap's row as last locked (the binning needs the tile count
         * before the lock; job_build checks it) */
        ULONG fw = ctx->display.bprow ? ctx->display.bprow / 4 : ((ULONG)ctx->width + 3) & ~3UL;
        if (fw < ctx->width)
            fw = ctx->width;
        c->frame_w = (UWORD)fw;
        t->width = (UWORD)fw;
        t->height = (UWORD)ctx->height;
        t->msaa = ctx->job_msaa ? 1 : 0;
        c->color_format = ctx->display.rb_swap ? 1 : 0;
    }
    c->pass_format[c->npass - 1] = c->color_format;
    t->hdr = c->color_format == 3;
    if (vc4_job_begin(&c->job[c->build], t, pools) < 0) {
        c->bad = TRUE;
        if (!c->why_bad)
            c->why_bad = "its frame is larger than its tile pools, or no memory for its lists";
    }
    /* the passes before the last: lists of their own, kept for the slot's next such job */
    {
        struct vc4_target pt = *t;
        int k;
        for (k = 0; k < c->npass - 1; k++) {
            struct vc4_job *x = &c->extra[c->build][k];
            if (!x->bcl.nblocks) {
                if (vc4_job_init_lists(x) < 0)
                    goto no_passes;
                x->caller_flushes = 1; /* as job[]'s (backend_vc4.c, context_new) */
            }
            pt.hdr = c->pass_format[k] == 3;
            if (vc4_job_begin(x, &pt, pools) < 0)
                goto no_passes;
        }
        c->slot_extras[c->build] = (UBYTE)(c->npass - 1);
        return;
no_passes:
        c->npass = 1; /* the draws go to job[build] alone, and the job is dropped */
        c->bad = TRUE;
        if (!c->why_bad)
            c->why_bad = "no memory for the lists of its passes (EXT_draw_buffers)";
    }
}

BOOL ogles2_vc4_job_has_draws(struct OGLES2Context *ctx)
{
    return VC4_CTX(ctx)->has_draws;
}

/* The default framebuffer's depth and stencil kept past this job: a T (or
 * LT) Z24S8 image of the frame's size, before the locks. */
BOOL ogles2_vc4_job_keep_zs(struct OGLES2Context *ctx)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    struct vc4_texture_layout lay;
    ULONG size;
    if (!ctx->depth_bits && !ctx->stencil_bits)
        return FALSE;
    if (c->zs.size && c->zs_w == c->frame_w && c->zs_h == ctx->height)
        return TRUE;
    if (c->zs.size)
        vc4_mem_free(&c->zs);
    if (ctx->job_msaa) {
        size = (ULONG)((c->frame_w + 31) / 32) * (ULONG)((ctx->height + 31) / 32) * VC4_TILE_FULL_RES;
    } else {
        vc4_texture_layout(&lay, c->frame_w, ctx->height, 4, 1, 1);
        size = lay.size;
    }
    if (vc4_mem_alloc(&c->zs, size) < 0)
        return FALSE;
    c->zs_w = c->frame_w;
    c->zs_h = (UWORD)ctx->height;
    return TRUE;
}

/* The colour's four samples a pixel kept past this job (job.c, "the samples of
 * a 4x MSAA default framebuffer"): VC4_TILE_FULL_RES a tile, 4.7 MB at 640x480,
 * made at the first frame rendered in parts; before the locks. Not cleared: a
 * job stores every tile before one loads any. */
BOOL ogles2_vc4_job_keep_ms(struct OGLES2Context *ctx)
{
    static BOOL told;
    struct vc4_ctx *c = VC4_CTX(ctx);
    ULONG size = (ULONG)((c->frame_w + 31) / 32) * (ULONG)((ctx->height + 31) / 32) * VC4_TILE_FULL_RES;
    if (c->ms.size && c->ms_w == c->frame_w && c->ms_h == ctx->height)
        return TRUE;
    if (c->ms.size)
        vc4_mem_free(&c->ms);
    c->ms_filled = FALSE;
    if (vc4_mem_alloc_dirty(&c->ms, size) < 0) {
        c->ms.size = 0;
        if (!told) {
            told = TRUE;
            ogles2_log("job: no memory to keep the 4x MSAA samples across a mid-frame flush: the edges drawn before it "
                       "stay averaged (logged once)");
        }
        return FALSE;
    }
    ogles2_log("job: 4x MSAA: the samples kept across a mid-frame flush, %lu bytes", size);
    c->ms_w = c->frame_w;
    c->ms_h = (UWORD)ctx->height;
    return TRUE;
}

const char *ogles2_vc4_job_check(struct OGLES2Context *ctx)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    return c->bad ? c->why_bad : 0;
}

/* What a job's target starts from: nothing loaded, stored or cleared yet,
 * and the values it would clear with. */
static void target_clears(const struct OGLES2Context *ctx, struct vc4_target *t, UBYTE color_format)
{
    t->load = t->store = t->clear = 0;
    t->clear_color = clear_word(ctx, color_format);
    if (t->hdr) { /* two words of two halves: R, G and B, A (R, B in the low ones) */
        const GLfloat *f = ctx->job_clear_rgba;
        t->clear_hdr[0] = (ULONG)ogles2_float_to_half(f[0]) | (ULONG)ogles2_float_to_half(f[1]) << 16;
        t->clear_hdr[1] = (ULONG)ogles2_float_to_half(f[2]) | (ULONG)ogles2_float_to_half(f[3]) << 16;
    }
    t->clear_z = 0xffffffu;
    t->clear_s = 0;
    if (ctx->job_clear_zs) {
        t->clear_z = (ULONG)(ctx->job_clear_depth * 16777215.0f + 0.5f) & 0xffffffu;
        t->clear_s = ctx->job_clear_stencil;
    }
}

/* The pixels of a row that the hardware gives an image in a frame w pixels wide */
static ULONG row_of(ULONG w, UBYTE tiling, ULONG cpp)
{
    ULONG a = vc4_utile_width(cpp) * (tiling == VC4_TILING_T ? 8 : 1);
    return (w + a - 1) & -a;
}

/* The width the hardware is to take the images' rows from (struct vc4_target's
 * row): a mip level's, when the pass has one above 0. It is one for colour and
 * depth together: with another image whose rows would then be wrong (a depth
 * renderbuffer of the level's size, now and then) it stays the frame's width,
 * and the level's rows are the wrong ones. */
static UWORD pass_row(const struct OGLES2Target *tg, const struct OGLES2Surface *color, const struct OGLES2Surface *zs)
{
    static BOOL told;
    ULONG row = color && color->row ? color->row : zs ? zs->row : 0;
    ULONG cpp = !color ? 0 : color->ub ? 8 : color->format == VC4_COLOR_BGR565 ? 2 : 4;
    if (!row)
        return 0;
    if ((!color || row_of(row, color->mem_format, cpp) == (color->row ? color->row : row_of(tg->w, color->mem_format, cpp))) &&
        (!zs || row_of(row, zs->mem_format, 4) == (zs->row ? zs->row : row_of(tg->w, zs->mem_format, 4))))
        return (UWORD)row;
    if (!told) {
        told = TRUE;
        ogles2_log("job: a mip level and a depth image whose rows differ in memory: the level is drawn wrong (logged once)");
    }
    return 0;
}

/* A framebuffer object's pass: colour attachment att (when it has an image),
 * the depth and stencil as the job started with them, stored by the last. */
static void object_pass(const struct OGLES2Context *ctx, const struct OGLES2Target *tg, struct vc4_target *t,
                        UBYTE att, UBYTE color_format, BOOL last)
{
    UBYTE noload = ctx->job_noload, nostore = ctx->job_discard;
    target_clears(ctx, t, color_format);
    memset(&t->color, 0, sizeof(t->color));
    memset(&t->zs, 0, sizeof(t->zs));
    if (tg->colors & (1 << att)) {
        surface(&tg->color[att], &t->color);
        if (!(nostore & OGLES2_DISCARD_COLOR))
            t->store |= VC4_COLOR;
        if (ctx->job_clear_color)
            t->clear |= VC4_COLOR;
        else if (!(noload & OGLES2_DISCARD_COLOR))
            t->load |= VC4_COLOR;
    }
    if (tg->has_z || tg->has_s) {
        surface(tg->has_z ? &tg->z : &tg->s, &t->zs);
        if (last && (nostore & (OGLES2_DISCARD_DEPTH | OGLES2_DISCARD_STENCIL)) !=
                        (OGLES2_DISCARD_DEPTH | OGLES2_DISCARD_STENCIL))
            t->store |= VC4_ZS;
        if (!ctx->job_clear_zs && (noload & (OGLES2_DISCARD_DEPTH | OGLES2_DISCARD_STENCIL)) !=
                                      (OGLES2_DISCARD_DEPTH | OGLES2_DISCARD_STENCIL))
            t->load |= VC4_ZS;
    }
    t->row = pass_row(tg, tg->colors & (1 << att) ? &tg->color[att] : 0, tg->has_z ? &tg->z : tg->has_s ? &tg->s : 0);
    if (!(t->load & VC4_ZS))
        t->clear |= VC4_ZS;
    if (!(t->load & VC4_COLOR) && !(t->clear & VC4_COLOR))
        t->clear |= VC4_COLOR; /* discarded: undefined, the tile buffer's is cleared */
}

BOOL ogles2_vc4_job_build(struct OGLES2Context *ctx, const struct OGLES2Target *tg, UBYTE keep)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    struct vc4_job *job = &c->job[c->build];
    struct vc4_target *t = &job->target;
    BOOL has_zs, store_zs = (keep & OGLES2_KEEP_ZS) != 0;
    int k;
    target_clears(ctx, t, c->color_format);
    if (!tg) {
        ULONG bprow = ctx->display.bprow, fw = bprow / 4;
        UWORD tiles = (UWORD)((fw + (t->msaa ? 31 : 63)) / (t->msaa ? 32 : 64));
        /* The picture is loaded unless cleared, or discarded before the job
         * began (job.c: the program's discard, or the swap's for a context
         * that does not preserve its colour): then neither the load (every
         * sample of it with 4x MSAA) nor, for the shadow below, the CPU's
         * copy of the bitmap into it. */
        BOOL load_color = !ctx->job_clear_color && !(ctx->job_noload & OGLES2_DISCARD_COLOR);
        /* A preserved picture in the screen buffer the last frame went into:
         * loaded from there (display.c, ogles2_display_ready). */
        ULONG shown = load_color ? ctx->display.sb_from_base : 0;
        /* The samples the frame's last job kept, in place of the picture (keep
         * has both only with 4x MSAA). ms_w is the row they were stored with. */
        BOOL load_ms = load_color && (keep & OGLES2_LOAD_MS) && c->ms.size && c->ms_filled && c->ms_w == bprow / 4 &&
                       c->ms_h == ctx->height;
        if (bprow & 15) {
            c->why_bad = "the display's rows are not a multiple of 16 bytes (VC4 stores rows of 4 pixels)";
            return FALSE;
        }
        if (tiles != job->tiles_x) {
            c->why_bad = "the display's row length changed since the job began";
            return FALSE;
        }
        t->width = (UWORD)fw;
        c->copy_to[c->build] = 0;
        if (!(ctx->display.base & 15) && vc4_os_gpu_reachable(ctx->display.base, bprow * (ULONG)ctx->height)) {
            t->color.bus = ogles2_vc4_bus(ctx->display.base);
        } else {
            /* The stores ignore the address's low 4 bits (the frame would
             * land up to 12 bytes early, over what lies before the bitmap:
             * P5 run 1, AllocBitMap's 0x...b4 and the allocator's header;
             * vc4_draw rasteroff), and cannot reach other memory: the
             * context's buffer, the bitmap's layout, copied after the
             * render (wait_render), the bitmap's picture copied in first
             * when the frame loads it. Every tile is stored, so the copy
             * back is the whole frame whether or not anything was loaded. */
            ULONG len = bprow * (ULONG)ctx->height;
            if (c->shadow.size < len) {
                if (c->shadow.size)
                    vc4_mem_free(&c->shadow);
                if (vc4_mem_alloc(&c->shadow, len) < 0) {
                    c->shadow.size = 0;
                    c->why_bad = "no GPU memory for a copy of the display's bitmap (it does not start on 16 "
                                 "bytes, or the GPU does not reach it)";
                    return FALSE;
                }
            }
            if (load_color && !load_ms && !shown)
                CopyMem((APTR)ctx->display.base, c->shadow.cpu, len);
            t->color.bus = c->shadow.bus;
            c->copy_to[c->build] = ctx->display.base;
            c->copy_len[c->build] = len;
        }
        t->color.tiling = VC4_TILING_RASTER;
        t->color.format = VC4_COLOR_RGBA8888;
        t->color_load_bus = shown ? ogles2_vc4_bus(shown) : 0;
        t->color_load_raster = 1;
        t->store = VC4_COLOR;
        if (ctx->job_clear_color)
            t->clear |= VC4_COLOR;
        else if (load_color)
            t->load |= VC4_COLOR;
        t->color_full_load = load_ms ? c->ms.bus : 0;
        t->color_full_store = 0;
        if ((keep & OGLES2_KEEP_MS) && c->ms.size && c->ms_w == fw) {
            t->color_full_store = c->ms.bus;
            c->ms_filled = TRUE;
        }
        has_zs = (ctx->depth_bits || ctx->stencil_bits) && c->zs.size && c->zs_w == fw;
        t->zs.bus = 0;
        if (has_zs && (store_zs || (ctx->zs_saved && !ctx->job_clear_zs))) {
            t->zs.bus = c->zs.bus;
            t->zs.tiling = vc4_size_is_lt(fw, ctx->height, 4) ? VC4_TILING_LT : VC4_TILING_T;
            t->zs_full = t->msaa;
            if (store_zs)
                t->store |= VC4_ZS;
            if (ctx->zs_saved && !ctx->job_clear_zs)
                t->load |= VC4_ZS;
        }
        if (!(t->load & VC4_ZS))
            t->clear |= VC4_ZS; /* EGL: undefined at a frame's start; the tile buffer's is cleared */
    } else {
        for (k = 0; k < c->npass; k++)
            object_pass(ctx, tg, &ogles2_vc4_pass_job(c, k)->target, c->pass_att[k], c->pass_format[k],
                        k == c->npass - 1);
    }
    for (k = 0; k < c->npass; k++)
        if (vc4_job_end_lists(ogles2_vc4_pass_job(c, k)) < 0) {
            c->why_bad = "out of GPU memory for its lists";
            return FALSE;
        }
    /* P5: each context's first jobs' targets, and with probe C (as the Pi 4's
     * clear line) every job's, logged at job_end (the bitmap is locked now) */
    if (ctx->frames < 2 || (ctx->probe & OGLES2_PROBE_LOG_CLEAR)) {
        c->told_target = 1;
        c->t_clear = t->clear; /* 4: the colour's samples */
        c->t_load = t->load | (t->color_full_load ? 4 : 0);
        c->t_store = t->store | (t->color_full_store ? 4 : 0);
        c->t_clear_z = t->clear_z, c->t_clear_s = t->clear_s;
        c->t_noload = !tg && !ctx->job_clear_color && (ctx->job_noload & OGLES2_DISCARD_COLOR);
    }
    c->why_bad = 0;
    return TRUE;
}

int ogles2_vc4_job_bin(struct OGLES2Context *ctx, const struct OGLES2Target *tg)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    int k;
    (void)tg;
    c->rendering = c->build;
    /* EXT_draw_buffers' passes before the last, to their end (the GPU is
     * ours: job.c's take_gpu). A render of one that does not finish is
     * reported as this step's: job.c resets the core and drops the job. */
    for (k = 0; k < c->npass - 1; k++) {
        struct vc4_job *x = &c->extra[c->build][k];
        c->stopped = x;
        if (vc4_job_bin(x, BIN_TIMEOUT_US) < 0)
            return x->out_of_overflow ? OGLES2_WAIT_ERROR : OGLES2_WAIT_TIMED_OUT;
        vc4_job_render_start(x);
        if (vc4_job_render_wait(x, RENDER_TIMEOUT_US) < 0)
            return OGLES2_WAIT_TIMED_OUT;
    }
    /* With one screen buffer nobody looks at the render after the swap till the
     * program's next flush: a binning that may run out of memory (1.5 MB before
     * the first request) is waited for, else a program that draws one large
     * frame and waits for its user never has it finished (m6_vsync way 14,
     * 2026-12-30). With more buffers the flip task looks (render_done). */
    if (c->bin_work > BIN_WORK_LARGE && !ogles2_display_flips_on_task(&ctx->display)) {
        struct vc4_job *j = &c->job[c->build];
        c->stopped = j;
        if (vc4_job_bin(j, BIN_TIMEOUT_US) < 0)
            return j->out_of_overflow ? OGLES2_WAIT_ERROR : OGLES2_WAIT_TIMED_OUT;
        return OGLES2_WAIT_OK;
    }
    /* The last: started, not waited for. job_render follows at once and its
     * render list waits for the binner on the GPU (WAIT_ON_SEMAPHORE after
     * the binning list's INCREMENT_SEMAPHORE, DEVELOPMENT_PLAN §7.7), so the
     * CPU builds the next frame while the GPU bins this one (2 ms a frame of
     * 80,000 indices on a Pi 3, SA68); the render wait serves the
     * binner's requests for memory meanwhile, and a binning that does not
     * finish is reported as its render (job.c resets the core and drops the
     * job, as for a binning). */
    c->stopped = &c->job[c->build];
    vc4_job_bin_start(&c->job[c->build]);
    return OGLES2_WAIT_OK;
}

UBYTE ogles2_vc4_job_render(struct OGLES2Context *ctx)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    running = &c->job[c->build];
    running_frame = ++frames;
    running_copy_to = c->copy_to[c->build];
    running_copy_len = c->copy_len[c->build];
    running_copy_from = c->shadow.cpu;
    vc4_job_render_start(running);
    unfinished = running;
    return running_frame;
}

/* The frame goes into the context's buffer, and the CPU copies it (wait_render). */
BOOL ogles2_vc4_job_copies(struct OGLES2Context *ctx)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    return !c->fbo && c->copy_to[c->build] != 0;
}

/* From the flip task (backend.h). A frame that is not the last one started
 * has finished: one job at a time. The binner of one still running gets the
 * memory it asks for here too, so that a program that waits for something
 * else after its swap has its picture finished and shown. */
BOOL ogles2_vc4_render_done(UBYTE frame)
{
    BOOL done;
    Forbid();
    done = !unfinished || frame != running_frame || vc4_job_render_poll(unfinished);
    Permit();
    return done;
}

int ogles2_vc4_wait_render(UBYTE frame)
{
    struct vc4_job *j = running;
    int r;
    if (!j || frame != running_frame) {
        /* Waited for already; or another task is at it (job.c's take_gpu):
         * until the GPU is done with it, that task reports what went wrong. */
        uint64_t t0 = vc4_os_time_us();
        while (!ogles2_vc4_render_done(frame) && vc4_os_time_us() - t0 < RENDER_TIMEOUT_US)
            ;
        return OGLES2_WAIT_OK;
    }
    running = 0;
    r = vc4_job_render_wait(j, RENDER_TIMEOUT_US);
    unfinished = 0;
    if (r < 0)
        return OGLES2_WAIT_TIMED_OUT;
    if (running_copy_to) {
        /* The frame from the context's buffer into the display's bitmap
         * (still locked: the front end unlocks it after this wait), out of
         * the CPU's cache before the front end's CachePostDMA over it. */
        vc4_os_invalidate(running_copy_from, running_copy_len);
        CopyMem(running_copy_from, (APTR)running_copy_to, running_copy_len);
        vc4_os_flush((const void *)running_copy_to, running_copy_len);
        running_copy_to = 0;
    }
    return OGLES2_WAIT_OK;
}

/* After a render that finished (the locks given up): the blocks its job
 * no longer needs, and the GPU's errors, the first few. */
void ogles2_vc4_job_retire(struct OGLES2Context *ctx)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    int k;
    ogles2_vc4_defer_free_all(c, c->rendering);
    /* ERRSTAT 0x1000 is the idle state; VCMBE (bit 14) comes with about one
     * job in 200 whose binner ran out of memory, the picture right
     * (PI3_PLAN §3.1): not an error. The job's passes too. */
    for (k = -1; k < c->slot_extras[c->rendering]; k++) {
        const struct vc4_job *j = k < 0 ? &c->job[c->rendering] : &c->extra[c->rendering][k];
        if ((j->errstat & ~(V3D_ERRSTAT_IDLE | 0x4000UL /* VCMBE */)) && errors_logged < 8) {
            errors_logged++;
            ogles2_log("job: the GPU reports ERRSTAT 0x%08lx after it, 0x%08lx after its binning (logged 8 times)",
                       (ULONG)j->errstat, (ULONG)j->errstat_bin);
        }
    }
    if (c->job[c->rendering].overflows && overflows_logged < 4) {
        overflows_logged++;
        ogles2_log("job: the binner asked for %ld more chunks of memory (logged 4 times)",
                   (ULONG)c->job[c->rendering].overflows);
    }
}

void ogles2_vc4_job_end(struct OGLES2Context *ctx, BOOL submitted)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    if (c->why_bad && !c->bad) /* job_build's reason (the frame was dropped: logged as an overflow) */
        ogles2_log("job: %s", (ULONG)c->why_bad);
    if (c->told_target) {
        c->told_target = 0;
        ogles2_log("job: frame %lu: clear %lx load %lx store %lx, depth 0x%06lx stencil %ld%s%s", ctx->frames,
                   (ULONG)c->t_clear, (ULONG)c->t_load, (ULONG)c->t_store, c->t_clear_z, (ULONG)c->t_clear_s,
                   (ULONG)(c->t_noload ? "; colour discarded, not loaded" : ""),
                   (ULONG)(submitted ? "" : " (not submitted)"));
    }
    c->why_bad = 0;
    if (submitted && c->copy_to[c->build] && !c->told_shadow) {
        c->told_shadow = TRUE;
        ogles2_log("job: the display's bitmap (0x%08lx) does not start on 16 bytes or is outside the GPU's memory: "
                   "drawn into a buffer of the context's and copied (logged once a context)",
                   c->copy_to[c->build]);
    }
    if (submitted) {
        c->build = (UBYTE)(1 - c->build);
    } else {
        /* Never submitted, and nothing of this context's runs (the flush
         * waited for its render first): what it would have freed goes now. */
        ogles2_vc4_defer_free_all(c, c->build);
    }
    c->has_draws = FALSE;
    c->bad = FALSE;
}

void ogles2_vc4_job_report_stop(struct OGLES2Context *ctx)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    const struct vc4_job *j = c->stopped ? c->stopped : &c->job[c->rendering];
    if (j->out_of_overflow)
        ogles2_log("job: the binner needed more than its pools' %ld overflow chunks", (ULONG)j->pools->overflow_chunks);
    else
        ogles2_log("job: binning stopped: CT0CA 0x%08lx CT0EA 0x%08lx; list 0x%08lx..0x%08lx",
                   (ULONG)vc4_read(V3D_CT0CA), (ULONG)vc4_read(V3D_CT0EA),
                   (ULONG)vc4_cl_start(&j->bcl), (ULONG)vc4_cl_end(&j->bcl));
}

void ogles2_vc4_job_free(struct OGLES2Context *ctx)
{
    struct vc4_ctx *c = VC4_CTX(ctx);
    if (c && c->zs.size)
        vc4_mem_free(&c->zs);
    if (c && c->ms.size)
        vc4_mem_free(&c->ms);
}
