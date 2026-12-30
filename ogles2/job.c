/*
 * Jobs (plan section 7.7): drawing as the GPU does it, one binning pass and
 * one render pass, into the default framebuffer or a framebuffer object
 * (ctx->job_fb). Here what is the same on every GPU (docs/PI3_PLAN.md
 * §5.1): when a job begins and ends, its serial (shared objects keep the
 * last job that used them, share.c), the glClear values it clears with, the
 * GPU submission lock, a render left running while the CPU builds the next
 * job (M6), the statistics and the reasons a job is dropped. The backend
 * builds, submits and waits (backend.h; V3D 4.2: ogles2/v3d/job_v3d.c).
 *
 *  - Locks: the GPU submission lock (plan 7.1) before the bitmap's, so a
 *    program waiting for the GPU never holds a bitmap; nothing is logged
 *    while a bitmap is locked (cybergraphics: no library calls then; exec's
 *    cache and semaphore calls are the exception).
 *  - The default framebuffer's depth and stencil are cleared at the start of
 *    every tile and neither loaded nor stored (plan 7.2: EGL leaves them
 *    undefined after a swap), except across a flush in the middle of a
 *    frame (glReadPixels, glFlush), which keeps them for the frame's next job,
 *    and with 4x MSAA the colour's four samples (below, bitmap_rendered).
 *    Its colour is loaded unless the job clears it or it was discarded
 *    before the job began: by the program (fbo.c), or by aglSwapBuffers for
 *    a context that does not preserve it (EGL_BUFFER_DESTROYED, the default
 *    but for an application's bitmap: frame.c, context.c).
 *  - A flush may return once the render is submitted (M6): a framebuffer
 *    object's job, and one on a screen of our own or on the screen a window
 *    is all of. ogles2_job_finish waits for it, at the next flush or before
 *    the CPU reads what it writes or changes what it reads (texture.c,
 *    buffer.c, fbo.c, frame.c). The submission lock is given up once the
 *    render is submitted: the next submitter, any context of any program,
 *    waits for that render on the GPU first (take_gpu), so programs take
 *    turns and none holds the lock across its CPU work.
 *  - The chain: a job flushed while this context's last render still runs
 *    does not wait for it. It is built and binned at once (the binner works
 *    beside the running render, into tile pools that render does not use)
 *    and its render goes to the GPU behind the running one: the render
 *    thread holds one render queued behind the one it runs (CT1QBA/QEA;
 *    measured on the Pi 4, PI3_PLAN section 10, 2026-11-11) and runs them in
 *    order. So up to two renders are on the GPU, pend (the newer) and pp
 *    (the older); a third job waits for pp first. Without it a program that
 *    draws into a texture and then onto the screen (SA68's Liquid
 *    Touch: the scene into a texture, the water over the screen) waited for
 *    each render before the next could go out, and the CPU and GPU took
 *    turns. ogles2_job_finish waits for both (pend's end is both's). Not for
 *    a mid-frame job of the default framebuffer (depth and stencil kept
 *    across it in one buffer), not on VC4 (job_can_queue 0), not with probe
 *    S; ENV:OGLES2/NoQueue (anything but 0) turns it off. A framebuffer
 *    object on the context's pools that meets a running render on them gets
 *    pools of its own from its next job on.
 *  - Drawing into another framebuffer renders the open job first (jobs v1).
 *    An object's job loads and stores its images in their own layouts,
 *    without the Y flip.
 *
 * Written for ogles2; PI3_PLAN P2 step 8 rewrote what had come from
 * PiStorm3D's frame handling.
 *
 * MIT licence (LICENSE).
 */
#include <exec/execbase.h>
#include <dos/var.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include "ogles2_internal.h"
#include "backend.h"
#include "v3d_gpu_lock.h"

#define GPU_LOCK_TIMEOUT_MS 5000
#define JOB_RETIRED_MAX (64UL * 1024 * 1024) /* replaced blocks an open job may keep from being freed */

/* The job generation (backend.h): changes whenever a backend starts a
 * control list afresh, so that a cache of addresses into one (draw.c's
 * state packets and uniform streams, texture.c's records) sees that they
 * are gone. One number for all contexts that only goes up: a cache that
 * outlives its context, or one context's cache looked at by another, can
 * never see a value again that it saw before. */
ULONG ogles2_job_gen = 0;

/* Starts the job if none is open: the backend's lists, then the job's
 * serial and an empty clear snapshot. */
void ogles2_job_begin(struct OGLES2Context *ctx)
{
    struct OGLES2Target tg;
    BOOL bad = FALSE;

    if (ctx->job_open) {
        if (ctx->job_fb == ctx->draw_fb && ctx->job_retired < JOB_RETIRED_MAX)
            return;
        /* Drawing into another framebuffer: the open job is rendered first
         * (jobs v1). The default framebuffer's depth and stencil are kept
         * for its next job, as at any mid-frame flush. So is a job for which
         * many blocks wait that the program has replaced since (a large
         * buffer or texture given again before each draw): here, before the
         * draw has put anything into it. */
        if (ctx->job_fb == ctx->draw_fb && !ctx->retired_flushes++)
            ogles2_log("job: %ld bytes of buffers and textures replaced since its first draw: the frame is "
                       "rendered in parts (logged once)", ctx->job_retired);
        ogles2_job_flush(ctx, FALSE);
    }
    ctx->job_retired = 0;
    if (ctx->draw_fb && !ogles2_fbo_target(ctx, ctx->draw_fb, FALSE, &tg))
        bad = TRUE; /* no memory for its tile pools: the job is dropped at the flush */
    ctx->job_own_pools = ctx->draw_fb && !bad && tg.ta_addr;
    ctx->job_fb = ctx->draw_fb;
    /* 4x MSAA on the default framebuffer only (plan 7.2). */
    ctx->job_msaa = !ctx->draw_fb && ctx->msaa;
    ctx->t_job_begin = ogles2_clock_us();
    ctx->job_discard = 0;
    if (ctx->draw_fb) {
        ctx->job_noload = ogles2_fbo_take_discarded(ctx->draw_fb);
    } else {
        /* Its colour discarded since its last job: by the program (fbo.c) or
         * by aglSwapBuffers for a context that does not preserve it
         * (frame.c). Depth and stencil go through zs_saved instead. */
        ctx->job_noload = ctx->default_discarded;
        ctx->default_discarded = 0;
    }
    ogles2_backend->job_begin(ctx, ctx->draw_fb && !bad ? &tg : 0, bad);
    ogles2_job_gen++;
    ctx->job_open = TRUE;
    /* Unique across contexts: a shared object's "last used by job N" names
     * one job of one member (share.c). */
    ObtainSemaphore(&OGLES2LibBase->lock);
    if (!++OGLES2LibBase->serial)
        ++OGLES2LibBase->serial; /* 0: never used */
    ctx->job_serial = OGLES2LibBase->serial;
    ReleaseSemaphore(&OGLES2LibBase->lock);
    if (ctx->share && ctx->share->nacting)
        ogles2_buffers_quiet(ctx);
    if (ctx->share && ctx->share->nspared)
        ogles2_textures_quiet(ctx);
    ctx->job_clear_color = FALSE;
    ctx->job_clear_zs = FALSE;
}

/* glClear's whole-framebuffer path: the tile buffer is cleared when the job
 * renders. The values are those current at the glClear (Mesa snapshots them
 * the same way), not at the flush. */
void ogles2_job_clear(struct OGLES2Context *ctx, GLbitfield mask)
{
    const GLfloat *c = ctx->state.clear_color;
    int k;

    ogles2_job_begin(ctx);
    if (mask & GL_COLOR_BUFFER_BIT) {
        ctx->job_clear_color = TRUE;
        for (k = 0; k < 4; k++) /* clamped to [0,1] by glClearColor */
            ctx->job_clear_rgba[k] = c[k];
    }
    /* The tile buffer clears depth and stencil together; each keeps the
     * value of the last glClear that named it (a stencil clear after a full
     * one must not take the newer glClearDepthf, dEQP depth_stencil_clear).
     * Before the job's first such clear neither holds anything yet. */
    if (mask & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) {
        if (!ctx->job_clear_zs) {
            ctx->job_clear_depth = 1.0f;
            ctx->job_clear_stencil = 0;
        }
        ctx->job_clear_zs = TRUE;
        if (mask & GL_DEPTH_BUFFER_BIT)
            ctx->job_clear_depth = ctx->state.clear_depth;
        if (mask & GL_STENCIL_BUFFER_BIT)
            ctx->job_clear_stencil = (UBYTE)ctx->state.clear_stencil; /* the low 8 bits (GLES 2.0 4.2.3) */
    }
}

/* The frame is over: nothing is kept for the next one. */
static void frame_over(struct OGLES2Context *ctx)
{
    ctx->zs_saved = FALSE;
    ctx->ms_saved = FALSE;
}

void ogles2_job_free(struct OGLES2Context *ctx)
{
    ogles2_backend->job_free(ctx);
    frame_over(ctx);
}

/* ---- the samples of a 4x MSAA default framebuffer across a mid-frame flush ----
 * The bitmap holds the colour resolved, for the display, glReadPixels and the
 * copies. Loaded back from there every sample of a pixel had the average, and
 * what the next job drew over a partly covered pixel left some of the old
 * colour in it (ogles3's e7ae961, 2026-12-26). So a job that drew and ends
 * before its frame stores the four samples too, as depth is kept, and the
 * frame's next job loads those, unless the bitmap is newer. Their memory (four
 * times the colour's) is taken at the first such flush; a frame of one job has
 * no use for it. */

/* The open job renders into the default framebuffer's bitmap. */
static void bitmap_rendered(struct OGLES2Context *ctx)
{
    struct OGLES2Library *l = OGLES2LibBase;
    int i;
    ctx->ms_job = ctx->job_serial;
    Forbid();
    for (i = 0; i < 16 && l->rendered[i].bitmap != ctx->display.bitmap; i++)
        ;
    if (i == 16) {
        i = l->rendered_next;
        l->rendered_next = (UBYTE)((i + 1) & 15);
        l->rendered[i].bitmap = ctx->display.bitmap;
    }
    l->rendered[i].job = ctx->job_serial;
    Permit();
}

/* No other context has since this one's last job (or it is not known: 16
 * other bitmaps rendered into since). */
static BOOL bitmap_ours(struct OGLES2Context *ctx)
{
    const struct OGLES2Library *l = OGLES2LibBase;
    BOOL ours = FALSE;
    int i;
    Forbid();
    for (i = 0; i < 16; i++)
        if (l->rendered[i].bitmap == ctx->display.bitmap)
            ours = l->rendered[i].job == ctx->ms_job;
    Permit();
    return ours;
}

/* The colour image after the GPU's write: nothing here. The CPU reads it
 * only through v3dcore's v3d_texture_load (texture.c's sync, glReadPixels,
 * glCopyTex*), which invalidates the level first; it was cleaned before
 * the render with everything else (clean_all). An exec cache call costs
 * about 41 us (M6): one less per framebuffer-object job. Depth and stencil
 * images are never read by the CPU. */
static void target_dma(const struct OGLES2Target *tg, BOOL after)
{
    (void)tg;
    (void)after;
}

/* Before the GPU reads anything the CPU wrote since the last flush (the
 * control lists, the state buffer, buffer copies, the render target): one
 * clean of the whole data cache. On Emu68 every exec cache call cleans the
 * whole cache whatever its range, about 41 microseconds each
 * (tests/perf/cachetime.c), and the flush made five of them (M6). Data
 * only: clearing the instruction cache would make Emu68 drop its
 * translated code. */
static void clean_all(void)
{
    CacheClearE(0, ~0UL, CACRF_ClearD); /* length ~0: the whole cache */
}

/* After a render: a GPU that did not finish reset, the CPU cache over what
 * it wrote, the locks released, the retire list, the colour image marked. */
static void after_render(struct OGLES2Context *ctx, struct OGLES2Framebuffer *fb, const struct OGLES2Target *tg,
                         int wr, BOOL holds_lock)
{
    ULONG t0;
    if (wr != OGLES2_WAIT_OK) {
        /* The reset needs the submission lock; a render left running gave
         * it up when it was submitted. */
        if (holds_lock || v3d_gpu_lock(ogles2_device_gpu_lock(), GPU_LOCK_TIMEOUT_MS)) {
            ogles2_device_reset("a render job it did not finish");
            if (!holds_lock)
                v3d_gpu_unlock(ogles2_device_gpu_lock());
        }
    }
    t0 = ogles2_clock_us();
    if (fb) {
        target_dma(tg, TRUE);
    } else {
        ogles2_display_dma(&ctx->display, TRUE);
        ogles2_display_unlock(&ctx->display);
    }
    ctx->sum_post += (double)(ULONG)(ogles2_clock_us() - t0);
    if (holds_lock)
        v3d_gpu_unlock(ogles2_device_gpu_lock());
    if (wr == OGLES2_WAIT_OK) {
        ogles2_backend->job_retire(ctx);
        if (fb)
            ogles2_fbo_rendered(ctx, fb);
    } else {
        ogles2_log("job: render %s", (ULONG)(wr == OGLES2_WAIT_TIMED_OUT ? "timed out" : "failed"));
        if (!fb)
            frame_over(ctx); /* neither depth nor the samples were stored */
    }
}

static void take_gpu(struct OGLES2Context *ctx);

/* The chain's older render has finished (or the GPU was reset): what
 * follows a render, for it alone: its blocks retired (not pend's), its
 * object's image marked. */
static void pp_done(struct OGLES2Context *ctx, int wr)
{
    ctx->pp_active = FALSE;
    if (wr != OGLES2_WAIT_OK)
        return; /* pend's after_render resets and reports */
    if (ogles2_backend->job_retire_upto)
        ogles2_backend->job_retire_upto(ctx, ctx->pp_seq);
    if (ctx->pp_fb)
        ogles2_fbo_rendered(ctx, ctx->pp_fb);
}

/* The render this context left running: waited for (unless another
 * submitter already saw it finish: take_gpu), then what follows a render.
 * With the chain's older render before it: that one has ended too (the GPU
 * renders in order). */
void ogles2_job_finish(struct OGLES2Context *ctx)
{
    int wr = OGLES2_WAIT_OK;
    BOOL done;
    ULONG t0;
    if (!ctx->pend)
        return;
    ctx->pend = FALSE;
    ObtainSemaphore(&OGLES2LibBase->lock);
    done = ctx->pend_done;
    ctx->pend_done = FALSE;
    if (OGLES2LibBase->pend_ctx == ctx)
        OGLES2LibBase->pend_ctx = 0;
    ReleaseSemaphore(&OGLES2LibBase->lock);
    if (!done) {
        /* Nothing else was submitted after it (take_gpu would have marked
         * it done); the wait reads the count modulo 256, so the chain's
         * older render still running reads as not done. */
        t0 = ogles2_clock_us();
        wr = ogles2_backend->wait_render(ctx->pend_frame);
        ctx->sum_render += (double)(ULONG)(ogles2_clock_us() - t0);
    }
    if (ctx->pp_active)
        pp_done(ctx, wr);
    after_render(ctx, ctx->pend_fb, &ctx->pend_tg, wr, FALSE);
}

/* ENV:OGLES2/NoQueue: set and not "0" (read at the context's first chance
 * to queue: the library stays loaded between programs). */
static BOOL no_queue(struct OGLES2Context *ctx)
{
    if (!ctx->no_queue) {
        char b[8];
        BOOL off = GetVar((STRPTR) "OGLES2/NoQueue", (STRPTR)b, sizeof(b), GVF_GLOBAL_ONLY) > 0 && b[0] != '0';
        ctx->no_queue = off ? 2 : 1;
        if (off)
            ogles2_log("job: ENV:OGLES2/NoQueue: jobs wait for the running render (no chain)");
    }
    return ctx->no_queue == 2;
}

/* A flush may leave its render running (see the top): a framebuffer
 * object's job, or one on a screen of our own or on the screen a window is
 * all of (display.c, window_is_screen). Never one whose bitmap lock
 * someone else may need: an application's bitmap can be drawn into by
 * another task, and the window mode's copy needs the finished frame. With
 * any number of contexts and programs (M6, plan 7.1 phase 2 within ogles2):
 * the submission lock is given up once the render is submitted, and the
 * next submitter waits for that render on the GPU (take_gpu). */
static BOOL may_defer(struct OGLES2Context *ctx, BOOL object)
{
    return object || ctx->display.own_screen || ctx->display.direct;
}

/* Before a submission, with the submission lock held: a render some
 * context left running finishes on the GPU first (one job on the GPU at a
 * time: the waits read the GPU's frame counts). This task's own other
 * context: waited for whole (job_finish). Another task's: only on the
 * GPU, and marked done, so its owner does not wait again (two renders past
 * its count could look like none at the count's wrap-around); the owner
 * does the rest at its next flush. Nobody holds the lock while it builds
 * its next frame, so programs take turns at the GPU and none waits for
 * another's CPU work (programs whose tasks wait for each other included). */
static void take_gpu(struct OGLES2Context *ctx)
{
    struct OGLES2Context *p;
    struct Task *t;
    UBYTE frame;
    int wr;
    ObtainSemaphore(&OGLES2LibBase->lock);
    p = OGLES2LibBase->pend_ctx;
    t = OGLES2LibBase->pend_task;
    frame = OGLES2LibBase->pend_frame;
    ReleaseSemaphore(&OGLES2LibBase->lock);
    if (!p || p == ctx)
        return;
    if (t == FindTask(0)) {
        ogles2_job_finish(p);
        return;
    }
    wr = ogles2_backend->wait_render(frame);
    if (wr != OGLES2_WAIT_OK)
        ogles2_device_reset("another program's render it did not finish");
    ObtainSemaphore(&OGLES2LibBase->lock);
    if (OGLES2LibBase->pend_ctx == p) { /* still not finished by its owner */
        p->pend_done = TRUE;
        OGLES2LibBase->pend_ctx = 0;
    }
    ReleaseSemaphore(&OGLES2LibBase->lock);
}

/* A job of the backend's own, not this file's (VC4's copy from the display): no
 * other program's render left on the GPU; the GPU's lock held. */
void ogles2_job_idle_gpu(struct OGLES2Context *ctx)
{
    take_gpu(ctx);
}

/* Renders the open job and, unless it may run on (may_defer), waits for
 * it. Returns FALSE if the frame was dropped (the reason is logged). */
BOOL ogles2_job_flush(struct OGLES2Context *ctx, BOOL frame_end)
{
    const struct OGLES2Backend *be = ogles2_backend;
    struct SignalSemaphore *gpu = ogles2_device_gpu_lock();
    int wb = OGLES2_WAIT_OK, wr = OGLES2_WAIT_OK;
    const char *drop = 0;
    struct OGLES2Framebuffer *fb = ctx->job_fb;
    struct OGLES2Target tg;
    UBYTE keep = 0;       /* OGLES2_KEEP_*: what the job stores for the frame's next one, or loads from the last */
    BOOL ms_kept = FALSE; /* the samples are there for the next job */
    ULONG t0, t1, t2, t3;
    BOOL defer, queue = FALSE;

    /* The chain (see the top): this job's render behind the running one,
     * not waited for. Decided from what the job's start found (its tile
     * pools), nothing computed here: the target's surfaces are set up
     * below, as for any job, and checked again there. Both on the
     * context's pools: the object among them gets its own from its next
     * job on. */
    if (ctx->job_open && ctx->pend && (fb || (frame_end && may_defer(ctx, FALSE))) && be->job_can_queue &&
        be->job_seq && !no_queue(ctx)) {
        BOOL own = fb && ctx->job_own_pools;
        if (!own && !ctx->pend_ta) {
            if (fb)
                ogles2_fbo_want_own_pools(fb);
            else if (ctx->pend_fb)
                ogles2_fbo_want_own_pools(ctx->pend_fb);
        } else if (be->job_can_queue(ctx)) {
            queue = TRUE;
        }
    }
    ogles2_flip_trace('j', fb != 0);
    if (!queue)
        ogles2_job_finish(ctx); /* the previous render, if it still runs */
    ogles2_flip_trace('f', fb != 0);
    if (!ctx->job_open) {
        if (frame_end)
            frame_over(ctx);
        return TRUE;
    }
    t0 = t1 = t2 = t3 = ogles2_clock_us();
    ctx->sum_build += (double)(ULONG)(t0 - ctx->t_job_begin);
    ctx->n_jobs++;
    /* Depth and stencil outlive a mid-frame flush when the job drew, and
     * also when it only loaded them or only cleared them: a job with nothing
     * but a colour clear between two read-backs must hand them on (dEQP-GLES2
     * multisample.stencil lost its stencil there). */
    if (!fb && !frame_end && (be->job_has_draws(ctx) || ctx->zs_saved || ctx->job_clear_zs) &&
        !(ctx->job_discard & (OGLES2_DISCARD_DEPTH | OGLES2_DISCARD_STENCIL)) &&
        be->job_keep_zs(ctx)) /* FALSE without depth and stencil, or memory */
        keep = OGLES2_KEEP_ZS;
    /* The samples: loaded if the last job kept them, this one loads the colour
     * and the bitmap is not newer (another context rendered into it since);
     * stored if the job drew. One that only cleared has the same colour in all
     * four, which the bitmap keeps; one that did nothing to the colour leaves
     * those loaded as they are. */
    if (!fb && ctx->job_msaa && be->job_keep_ms && !(ctx->probe & OGLES2_PROBE_NO_MS_SAVE)) {
        if (ctx->ms_saved && !ctx->job_clear_color && !(ctx->job_noload & OGLES2_DISCARD_COLOR) && bitmap_ours(ctx))
            keep |= OGLES2_LOAD_MS;
        if (!frame_end) {
            BOOL drew = be->job_has_draws(ctx);
            if (drew && be->job_keep_ms(ctx))
                keep |= OGLES2_KEEP_MS;
            ms_kept = (keep & (drew ? OGLES2_KEEP_MS : OGLES2_LOAD_MS)) != 0;
        }
    }
    if ((drop = be->job_check(ctx)) != 0)
        goto out;
    if (fb && !ogles2_fbo_target(ctx, fb, TRUE, &tg)) {
        drop = "the framebuffer object's images have no GPU memory";
        goto out;
    }
    if (queue && (!ctx->pend || (fb ? tg.ta_addr : 0) == ctx->pend_ta)) {
        /* (Its pools were made anew, waiting for the running render, or
         * are the running render's after all: an ordinary job.) */
        queue = FALSE;
        ogles2_job_finish(ctx);
    }
    defer = may_defer(ctx, fb != 0);
    /* Screen buffers (display.c): the one this job writes off the display
     * first, and with a preserved colour the shown picture copied into it
     * if the job loads its colour (or left for the job to load); before the
     * submission lock, so nobody waits for the display behind this program. */
    if (!fb)
        ogles2_display_ready(&ctx->display, !ctx->job_clear_color && !(ctx->job_noload & OGLES2_DISCARD_COLOR),
                             TRUE);
    if (!v3d_gpu_lock(gpu, GPU_LOCK_TIMEOUT_MS)) {
        drop = "the GPU stayed busy (another program holds the submission lock)";
        goto out;
    }
    take_gpu(ctx); /* with the lock: a render left running finishes first */
    if (queue) {
        BOOL done;
        ObtainSemaphore(&OGLES2LibBase->lock);
        done = ctx->pend_done;
        ReleaseSemaphore(&OGLES2LibBase->lock);
        if (!ctx->pend || done) {
            /* Another program's submission waited for ours (and its render
             * ran after it): the counts no longer follow ours; an ordinary
             * job. */
            queue = FALSE;
            ogles2_job_finish(ctx);
        } else if (ctx->pp_active) {
            /* Two renders on the GPU already: the older one ends first. */
            int w = be->wait_render(ctx->pp_frame);
            ctx->n_chain_waits++;
            pp_done(ctx, w);
            if (w != OGLES2_WAIT_OK) {
                queue = FALSE;
                ogles2_job_finish(ctx); /* pend failed too: the reset and the report */
            }
        }
    }
    if (!fb && !ogles2_display_lock(&ctx->display)) {
        v3d_gpu_unlock(gpu);
        drop = "the render bitmap could not be locked";
        goto out;
    }
    if (!fb) {
        ctx->display.sb_drawn = TRUE; /* screen buffers: this frame has a picture to show */
        bitmap_rendered(ctx);
    }

    if (!be->job_build(ctx, fb ? &tg : 0, keep)) {
        if (!fb)
            ogles2_display_unlock(&ctx->display);
        v3d_gpu_unlock(gpu);
        drop = "a control list overflowed";
        goto out;
    }
    if (!fb) {
        ogles2_display_shown_loaded(&ctx->display);
        if (be->job_copies && be->job_copies(ctx))
            defer = FALSE;
    }
    t1 = ogles2_clock_us();
    ctx->sum_list += (double)(ULONG)(t1 - t0);
    clean_all(); /* the target's lines and the lists the CPU wrote */
    t2 = ogles2_clock_us();
    ctx->sum_pre += (double)(ULONG)(t2 - t1);
    t1 = t2;
    wb = be->job_bin(ctx, fb ? &tg : 0);
    t2 = ogles2_clock_us();
    ctx->sum_bin += (double)(ULONG)(t2 - t1);
    if (wb == OGLES2_WAIT_OK && queue) {
        /* Its render behind pend's on the GPU: pend becomes the older one
         * (pp) and this the newer; it ends one render after pend's, whatever
         * the count reads now. Another submitter waits for it. */
        be->job_render(ctx);
        if (!fb)
            ogles2_display_unlock(&ctx->display); /* as below for a render left running */
        ctx->pp_active = TRUE;
        ctx->pp_frame = ctx->pend_frame;
        ctx->pp_serial = ctx->pend_serial;
        ctx->pp_seq = ctx->pend_seq;
        ctx->pp_fb = ctx->pend_fb;
        ctx->pp_tg = ctx->pend_tg;
        ctx->pend_frame = (UBYTE)(ctx->pend_frame + 1);
        ctx->pend_serial = ctx->job_serial;
        ctx->pend_seq = be->job_seq(ctx);
        ctx->pend_ta = fb ? tg.ta_addr : 0;
        ctx->pend_fb = fb;
        if (fb)
            ctx->pend_tg = tg;
        ctx->pend_done = FALSE;
        ObtainSemaphore(&OGLES2LibBase->lock);
        OGLES2LibBase->pend_ctx = ctx;
        OGLES2LibBase->pend_task = FindTask(0);
        OGLES2LibBase->pend_frame = ctx->pend_frame;
        ReleaseSemaphore(&OGLES2LibBase->lock);
        ctx->n_queued++;
        v3d_gpu_unlock(gpu);
        ctx->frames++;
        be->job_end(ctx, TRUE);
        ogles2_job_gen++;
        ctx->job_open = FALSE;
        if (frame_end)
            frame_over(ctx);
        return TRUE;
    }
    if (wb == OGLES2_WAIT_OK) {
        UBYTE frame_no = be->job_render(ctx);
        ogles2_flip_trace('k', fb != 0);
        if (defer) {
            /* The render runs on; ogles2_job_finish waits for it. The
             * screen's bitmap is unlocked now: it is on display, so it does
             * not move, and the lock held across the program's next frame
             * blocked input.device (P96's pointer is drawn into the screen
             * bitmap): ioquake3's input handler removal hung on it at exit. */
            if (!fb)
                ogles2_display_unlock(&ctx->display);
            ctx->pend = TRUE;
            ctx->pend_frame = frame_no;
            ctx->pend_serial = ctx->job_serial;
            ctx->pend_seq = be->job_seq ? be->job_seq(ctx) : 0;
            ctx->pend_ta = fb ? tg.ta_addr : 0;
            ctx->pend_fb = fb;
            ctx->pend_done = FALSE;
            ObtainSemaphore(&OGLES2LibBase->lock);
            OGLES2LibBase->pend_ctx = ctx;
            OGLES2LibBase->pend_task = FindTask(0);
            OGLES2LibBase->pend_frame = frame_no;
            ReleaseSemaphore(&OGLES2LibBase->lock);
            /* The lock goes now, not at the program's next flush: the next
             * submitter, of any program, waits for this render on the GPU
             * (take_gpu). */
            v3d_gpu_unlock(gpu);
            if (fb)
                ctx->pend_tg = tg;
            ctx->frames++;
            be->job_end(ctx, TRUE);
            ogles2_job_gen++;
            ctx->job_open = FALSE;
            if (fb) {
                if (frame_end)
                    frame_over(ctx);
            } else {
                ctx->zs_saved = (keep & OGLES2_KEEP_ZS) != 0; /* undone if the render fails */
                ctx->ms_saved = ms_kept;
            }
            return TRUE;
        }
        wr = be->wait_render(frame_no);
        t3 = ogles2_clock_us();
        ctx->sum_render += (double)(ULONG)(t3 - t2);
        after_render(ctx, fb, &tg, wr, TRUE);
    } else {
        /* A job the GPU did not finish leaves it busy or stopped: reset it
         * before anyone submits again (plan 9 M4); a render this one was to
         * queue behind is waited for first (the reset would cut it short). */
        if (queue)
            ogles2_job_finish(ctx);
        ogles2_device_reset("a binning job it did not finish");
        if (fb) {
            target_dma(&tg, TRUE);
        } else {
            ogles2_display_dma(&ctx->display, TRUE);
            ogles2_display_unlock(&ctx->display);
        }
        v3d_gpu_unlock(gpu);
        drop = wb == OGLES2_WAIT_TIMED_OUT ? "binning timed out" : "binning failed";
        be->job_report_stop(ctx);
    }
    ctx->frames++;
    be->job_end(ctx, TRUE);
    ogles2_job_gen++;
    ctx->job_open = FALSE;

out:
    if (ctx->job_open) { /* dropped before it was submitted */
        be->job_end(ctx, FALSE);
        ctx->job_open = FALSE;
    }
    if (fb) {
        /* The default framebuffer's saved depth and stencil stay for its
         * next job, unless the frame ends here. */
        if (frame_end)
            frame_over(ctx);
    } else {
        /* The next job loads depth and stencil only if this one stored them
         * and rendered (a frame end stores nothing); so the samples. */
        ctx->zs_saved = !drop && wr == OGLES2_WAIT_OK && (keep & OGLES2_KEEP_ZS);
        ctx->ms_saved = !drop && wr == OGLES2_WAIT_OK && ms_kept;
    }
    if (drop) {
        ctx->frames_dropped++;
        ogles2_log("job: frame dropped: %s", (ULONG)drop);
        return FALSE;
    }
    return wr == OGLES2_WAIT_OK;
}

BOOL ogles2_job_has_draws(struct OGLES2Context *ctx)
{
    return ctx->job_open && ogles2_backend->job_has_draws(ctx);
}

/* aglDestroyContext: forget an open job (nothing was submitted). */
void ogles2_job_discard(struct OGLES2Context *ctx)
{
    ogles2_job_finish(ctx);
    if (ctx->job_open) {
        ogles2_backend->job_end(ctx, FALSE);
        ctx->job_open = FALSE;
    }
}
