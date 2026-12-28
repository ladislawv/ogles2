/*
 * Contexts (plan section 6.4) and the entries every program calls first:
 * glGetError and glGetString. A context owns its surface (display.c) and its
 * GPU pools (v3dcore's V3DContext, device.c).
 */
#include <exec/memory.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/utility.h>
#include <dos/var.h>
#include <proto/dos.h>
#include <libraries/ogles2.h>
#include "ogles2_internal.h"
#include "backend.h"

void ogles2_error(struct OGLES2Context *ctx, GLenum error)
{
    if (ctx && ctx->dbg) /* KHR_debug: each error a message, the first kept or not */
        ogles2_debug_error(ctx, error);
    if (ctx && ctx->error == GL_NO_ERROR)
        ctx->error = error;
}

/* Tags this library acts on; the rest are logged once per context. */
static BOOL known_tag(Tag t)
{
    switch (t) {
    case OGLES2_CCT_WINDOW:
    case OGLES2_CCT_BITMAP:
    case OGLES2_CCT_MODEID:
    case OGLES2_CCT_CONTEXT_FOR_MODEID:
    case OGLES2_CCT_DEPTH:
    case OGLES2_CCT_STENCIL:
    case OGLES2_CCT_VSYNC:
    case OGLES2_CCT_GET_WIDTH:
    case OGLES2_CCT_GET_HEIGHT:
    case OGLES2_CCT_PISTORM_STATE_ONLY:
    case OGLES2_CCT_PISTORM_WIDTH:
    case OGLES2_CCT_PISTORM_HEIGHT:
    case OGLES2_CCT_PISTORM_GET_WINDOW:
    case OGLES2_CCT_PISTORM_MSAA:
    case OGLES2_CCT_DEBUG_SHADER_LOG:
    case OGLES2_CCT_SHARE_WITH:
    case OGLES2_CCT_PISTORM_SWAP_BEHAVIOR:
    case OGLES2_CCT_PISTORM_BUFFERS:
        return TRUE;
    default:
        return FALSE;
    }
}

struct OGLES2Context *ogles2_aglCreateContext2(ULONG *errcode, struct TagItem *tags)
{
    struct OGLES2Context *ctx;
    struct TagItem *state = tags, *t;
    BOOL state_only = GetTagData(OGLES2_CCT_PISTORM_STATE_ONLY, FALSE, tags) ? TRUE : FALSE;
    ULONG depth = GetTagData(OGLES2_CCT_DEPTH, 0, tags);
    ULONG stencil = GetTagData(OGLES2_CCT_STENCIL, 0, tags);
    BOOL debug_shader_log = GetTagData(OGLES2_CCT_DEBUG_SHADER_LOG, FALSE, tags) ? TRUE : FALSE;
    struct OGLES2Context *with = (struct OGLES2Context *)GetTagData(OGLES2_CCT_SHARE_WITH, 0, tags);
    ULONG why = OGLES2_CCE_OK;

    if ((t = FindTagItem(OGLES2_CCT_PISTORM_SWAP_BEHAVIOR, tags)) != 0 && t->ti_Data != OGLES2_SWAP_PRESERVED &&
        t->ti_Data != OGLES2_SWAP_DESTROYED) {
        ogles2_log("aglCreateContext2: OGLES2_CCT_PISTORM_SWAP_BEHAVIOR 0x%08lx is neither PRESERVED nor DESTROYED",
                   t->ti_Data);
        why = OGLES2_CCE_BAD_TAGS;
        goto fail;
    }
    if ((t = FindTagItem(OGLES2_CCT_PISTORM_BUFFERS, tags)) != 0 && (t->ti_Data < 1 || t->ti_Data > 3)) {
        ogles2_log("aglCreateContext2: OGLES2_CCT_PISTORM_BUFFERS %ld is not 1, 2 or 3", t->ti_Data);
        why = OGLES2_CCE_BAD_TAGS;
        goto fail;
    }
    if (with && !ogles2_context_valid(with)) {
        ogles2_log("aglCreateContext2: OGLES2_CCT_SHARE_WITH 0x%08lx is not a context", (ULONG)with);
        why = OGLES2_CCE_BAD_TAGS;
        goto fail;
    }
    /* Opened even for a state-only context, so GL_RENDERER is real when a
     * GPU exists. */
    if (!ogles2_device_open() && !state_only) {
        why = OGLES2_CCE_NO_GPU;
        goto fail;
    }
    ctx = AllocVec(sizeof(*ctx), MEMF_ANY | MEMF_CLEAR);
    if (!ctx) {
        why = OGLES2_CCE_NOMEM;
        goto fail;
    }
    ctx->magic = OGLES2_CONTEXT_MAGIC;
    ctx->debug_shader_log = debug_shader_log;
    ctx->error = GL_NO_ERROR;
    ogles2_state_init(ctx);
    /* The objects: with's group, or one of its own (share.c). */
    if (!ogles2_share_join(ctx, with)) {
        why = OGLES2_CCE_NOMEM;
        goto fail_ctx;
    }

    while ((t = NextTagItem(&state)))
        if (!known_tag(t->ti_Tag))
            ogles2_log("aglCreateContext2: tag 0x%08lx = 0x%08lx not supported yet", t->ti_Tag,
                       t->ti_Data);

    if (!state_only) {
        int v3d_depth;
        BOOL decode_etc1 = FALSE; /* E: the Pi 3 decodes ETC1 into RGB8, as until 1.5-beta3 */
        char var[16];
        if (GetVar((STRPTR) "OGLES2/Probe", (STRPTR)var, sizeof(var), GVF_GLOBAL_ONLY) > 0) {
            const char *p;
            for (p = var; *p; p++) {
                if (*p == 'D')
                    ctx->probe |= OGLES2_PROBE_STORE_DITHER;
                else if (*p == 'C')
                    ctx->probe |= OGLES2_PROBE_LOG_CLEAR;
                else if (*p == 'Y')
                    ctx->probe |= OGLES2_PROBE_FLIP_Y;
                else if (*p == 'S')
                    ctx->probe |= OGLES2_PROBE_SEMAPHORE;
                else if (*p == 'T')
                    ctx->probe |= OGLES2_PROBE_TRACE;
                else if (*p == 'P')
                    ctx->probe |= OGLES2_PROBE_PERIODIC;
                else if (*p == 'A')
                    ctx->probe |= OGLES2_PROBE_ADDR;
                else if (*p == 'M')
                    ctx->probe |= OGLES2_PROBE_CPU_MIPMAP;
                else if (*p == 'U')
                    ctx->probe |= OGLES2_PROBE_CPU_UPLOAD;
                else if (*p == 'K')
                    ctx->probe |= OGLES2_PROBE_CPU_COPY;
                else if (*p == 'V')
                    ctx->probe |= OGLES2_PROBE_VC4KEYS;
                else if (*p == 'R')
                    ctx->probe |= OGLES2_PROBE_VC4RECORDS;
                else if (*p == 'X')
                    ctx->probe |= OGLES2_PROBE_NO_MS_SAVE;
                else if (*p == 'N')
                    ctx->probe |= OGLES2_PROBE_WHOLE_STREAMS;
                else if (*p == 'E')
                    decode_etc1 = TRUE;
                else if (*p == 'W')
                    ctx->probe |= OGLES2_PROBE_DRAW_TIME;
            }
            ogles2_log("aglCreateContext2: probes \"%s\" (ENV:OGLES2/Probe)", var);
            if ((ctx->probe & OGLES2_PROBE_ADDR) &&
                GetVar((STRPTR) "OGLES2/ProbeAddr", (STRPTR)var, sizeof(var), GVF_GLOBAL_ONLY) > 0) {
                const char *p;
                for (p = var; *p; p++) {
                    int dgt = *p >= '0' && *p <= '9' ? *p - '0'
                            : *p >= 'a' && *p <= 'f' ? *p - 'a' + 10
                            : *p >= 'A' && *p <= 'F' ? *p - 'A' + 10 : -1;
                    if (dgt >= 0)
                        ctx->probe_addr = ctx->probe_addr * 16 + (ULONG)dgt;
                }
                ogles2_log("aglCreateContext2: probe A: positions at 0x%08lx (%s)", ctx->probe_addr,
                           (ULONG)(ogles2_device_gpu_reachable(ctx->probe_addr, 4096)
                                       ? "inside the GPU-visible RAM"
                                       : "OUTSIDE the GPU-visible RAM"));
            }
        }
        ogles2_tex_decode_etc1 = decode_etc1;
        if (!ogles2_display_open(&ctx->display, tags, &why))
            goto fail_ctx;
        ctx->width = ctx->display.width;
        ctx->height = ctx->display.height;
        /* Plan section 7.2: any stencil gives D24S8; otherwise up to 16 bits
         * of depth D16, more D32F. The tile buffer holds them; the default
         * framebuffer never stores them (job.c). */
        if (stencil) {
            ctx->depth_bits = 24;
            ctx->stencil_bits = 8;
            ctx->depth_format = OGLES2_DEPTH_24;
            v3d_depth = 32;
        } else if (depth == 0) {
            ctx->depth_bits = 0;
            ctx->depth_format = OGLES2_DEPTH_16;
            v3d_depth = 16; /* the smallest pools; depth is never used */
        } else if (depth <= 16) {
            ctx->depth_bits = 16;
            ctx->depth_format = OGLES2_DEPTH_16;
            v3d_depth = 16;
        } else {
            ctx->depth_bits = 32;
            ctx->depth_format = OGLES2_DEPTH_32F;
            v3d_depth = 32;
        }
        /* 4x MSAA (plan 7.2): the tag, else ENV:OGLES2/MSAA. */
        if ((t = FindTagItem(OGLES2_CCT_PISTORM_MSAA, tags)) != 0)
            ctx->msaa = t->ti_Data >= 2;
        else if (GetVar((STRPTR) "OGLES2/MSAA", (STRPTR)var, sizeof(var), GVF_GLOBAL_ONLY) > 0)
            ctx->msaa = var[0] >= '2' && var[0] <= '9';
        /* The colour after aglSwapBuffers (frame.c; EGL_SWAP_BEHAVIOR, whose
         * initial value EGL leaves to the implementation): the tag, else
         * ENV:OGLES2/SwapPreserve, else destroyed, as phone drivers' EGL
         * gives it: the next frame's first job does not read the old
         * picture back into the tiles (all of it, for a program that never
         * clears its colour: Quake III). The library's own displays are
         * written by the GPU alone (display.c): a screen of its own and a
         * window that is all of its screen show what the GPU stores
         * (whatever else opens there is drawn over by the next frame
         * anyway), and the window copy's bitmap is the library's, only read
         * (the ClipBlit, glReadPixels, glCopyTex*). An application's bitmap
         * is the program's: it may draw into it between frames (text over
         * the picture, a background under the next frame) and present it
         * itself, so its picture is kept unless asked. aglSetBitmap and
         * aglSetParams2's window keep a context's kind of display. */
        {
            const char *from;
            if ((t = FindTagItem(OGLES2_CCT_PISTORM_SWAP_BEHAVIOR, tags)) != 0) {
                ctx->swap_preserve = t->ti_Data == OGLES2_SWAP_PRESERVED;
                from = "OGLES2_CCT_PISTORM_SWAP_BEHAVIOR";
            } else if (GetVar((STRPTR) "OGLES2/SwapPreserve", (STRPTR)var, sizeof(var), GVF_GLOBAL_ONLY) > 0) {
                ctx->swap_preserve = var[0] == '1';
                from = "ENV:OGLES2/SwapPreserve";
            } else {
                ctx->swap_preserve = GetTagData(OGLES2_CCT_BITMAP, 0, tags) != 0;
                from = ctx->swap_preserve ? "the default for an application's bitmap" : "the default";
            }
            ogles2_log("aglCreateContext2: the colour %s by aglSwapBuffers (%s)",
                       (ULONG)(ctx->swap_preserve ? "preserved" : "destroyed"), (ULONG)from);
        }
        ctx->v3d = ogles2_device_context_new((UWORD)ctx->width, (UWORD)ctx->height, v3d_depth, ctx->msaa);
        if (!ctx->v3d) {
            ogles2_display_close(&ctx->display);
            why = OGLES2_CCE_NOMEM;
            goto fail_ctx;
        }
        ObtainSemaphore(&OGLES2LibBase->lock);
        OGLES2LibBase->contexts++;
        ReleaseSemaphore(&OGLES2LibBase->lock);
    }
    ctx->default_draw_buffer = GL_BACK; /* EXT_draw_buffers */
    ogles2_fb_update(ctx); /* the default framebuffer is drawn into */
    ctx->viewport[2] = ctx->scissor[2] = (GLint)ctx->width;
    ctx->viewport[3] = ctx->scissor[3] = (GLint)ctx->height;

    if ((t = FindTagItem(OGLES2_CCT_GET_WIDTH, tags)) && t->ti_Data)
        *(ULONG *)t->ti_Data = ctx->width;
    if ((t = FindTagItem(OGLES2_CCT_GET_HEIGHT, tags)) && t->ti_Data)
        *(ULONG *)t->ti_Data = ctx->height;
    if ((t = FindTagItem(OGLES2_CCT_PISTORM_GET_WINDOW, tags)) && t->ti_Data)
        *(struct Window **)t->ti_Data =
            ctx->display.input_window ? ctx->display.input_window : ctx->display.window;
    ogles2_log("aglCreateContext2: context 0x%08lx, %ldx%ld%s", (ULONG)ctx, ctx->width, ctx->height,
               (ULONG)(state_only ? ", state only" : ""));
    if (with)
        ogles2_log("aglCreateContext2: context 0x%08lx shares objects with 0x%08lx (%ld in the group)",
                   (ULONG)ctx, (ULONG)with, ctx->share->members);
    if (errcode)
        *errcode = OGLES2_CCE_OK;
    return ctx;

fail_ctx:
    ogles2_share_leave(ctx); /* nothing made yet: a group of its own is freed */
    ctx->magic = 0;
    FreeVec(ctx);
fail:
    ogles2_log("aglCreateContext2: failed, error %ld", why);
    if (errcode)
        *errcode = why;
    return 0;
}

void ogles2_aglDestroyContext(struct OGLES2Context *ctx)
{
    struct SignalSemaphore *group;
    if (!ogles2_context_valid(ctx))
        return;
    /* A member of a shared group goes under the group's semaphore, as every
     * call into a member (share.c). */
    if ((group = ctx->share_lock))
        ObtainSemaphore(group);
    ogles2_log("aglDestroyContext: context 0x%08lx: freeing", (ULONG)ctx);
    ogles2_job_discard(ctx);
    ogles2_trace(ctx, "aglDestroyContext: the job finished", -1, 0);
    ogles2_draw_free(ctx);
    ogles2_job_free(ctx);
    ogles2_trace(ctx, "aglDestroyContext: draw and job state freed", -1, 0);
    ogles2_objects_free(ctx);
    ogles2_vc4keys_report(ctx); /* probe V: after the programs' own summaries */
    ogles2_trace(ctx, "aglDestroyContext: programs and shaders freed", -1, 0);
    ogles2_fbo_free(ctx); /* before the textures: renderbuffers' colour storage is theirs */
    ogles2_textures_free(ctx);
    ogles2_trace(ctx, "aglDestroyContext: framebuffers and textures freed", -1, 0);
    ogles2_vaos_free(ctx);
    ogles2_buffers_free(ctx);
    ogles2_trace(ctx, "aglDestroyContext: buffers freed", -1, 0);
    ogles2_debug_free(ctx);
    /* The modules freed the shared objects if it was the group's last
     * member (share.c), else only what is the context's own. A group with
     * other members stays, its semaphore with it. */
    ogles2_share_leave(ctx);
    if (group)
        ReleaseSemaphore(group);
    if (ctx->v3d) {
        ObtainSemaphore(&OGLES2LibBase->lock);
        OGLES2LibBase->contexts--;
        if (OGLES2LibBase->pend_ctx == ctx) /* ogles2_job_discard waited for it */
            OGLES2LibBase->pend_ctx = 0;
        ReleaseSemaphore(&OGLES2LibBase->lock);
    }
    ogles2_device_context_free(ctx->v3d);
    ogles2_display_close(&ctx->display);
    ogles2_log("aglDestroyContext: context 0x%08lx (%lu frames, %lu dropped, %lu binning blocks added)",
               (ULONG)ctx, ctx->frames, ctx->frames_dropped, ctx->chained_blocks);
    if (ctx->n_queued)
        ogles2_log("job: %lu jobs chained behind a running render (%lu of them waited for an older one "
                   "first)", ctx->n_queued, ctx->n_chain_waits);
    if (ctx->n_tex_drawn || ctx->n_tex_prepared)
        ogles2_log("textures: %lu GPU copies made at a draw, %lu before it (OGLES2_CCT_PISTORM_PREPARE_TEXTURE)",
                   ctx->n_tex_drawn, ctx->n_tex_prepared);
    if (ctx->n_buf_made)
        ogles2_log("static buffers: %lu GPU copies (an array's, the indices') made at a draw, %lu before it "
                   "(OGLES2_CCT_PISTORM_PREPARE_VERTEX_ARRAY)",
                   ctx->n_buf_made - ctx->n_buf_prepared, ctx->n_buf_prepared);
    if (ctx->n_jobs)
        ogles2_log("timing: %lu jobs, each on average: %lu us of CPU work before its flush, %lu us "
                   "waiting for binning, %lu us for the render",
                   ctx->n_jobs, (ULONG)(ctx->sum_build / ctx->n_jobs), (ULONG)(ctx->sum_bin / ctx->n_jobs),
                   (ULONG)(ctx->sum_render / ctx->n_jobs));
    if (ctx->n_jobs)
        ogles2_log("timing: and in each flush %lu us building the render list, %lu us for the CPU cache "
                   "before the GPU, %lu us after",
                   (ULONG)(ctx->sum_list / ctx->n_jobs), (ULONG)(ctx->sum_pre / ctx->n_jobs),
                   (ULONG)(ctx->sum_post / ctx->n_jobs));
    if (ctx->n_swaps > 1)
        ogles2_log("timing: %lu swaps, %lu us from one to the next on average, %lu us of it presenting",
                   ctx->n_swaps, (ULONG)(ctx->sum_frame / (ctx->n_swaps - 1)),
                   (ULONG)(ctx->sum_present / ctx->n_swaps));
    if (ctx->n_swaps) {
        /* Uploads as totals: most happen while the program loads. Draws and uploads timed only with probe W or P
         * (draw.c's draw_clock_start, ogles2_upload_timed). */
        if (ctx->probe & OGLES2_PROBE_TIMED)
            ogles2_log("timing: per frame %lu draws, %lu us in them; in all %lu ms in glBuffer(Sub)Data, "
                       "%lu ms in glTex(Sub)Image2D",
                       ctx->n_draws / ctx->n_swaps, (ULONG)(ctx->sum_draw / ctx->n_swaps),
                       (ULONG)(ctx->sum_bufdata / 1000), (ULONG)(ctx->sum_teximage / 1000));
        else
            ogles2_log("timing: per frame %lu draws (their time and the uploads' with ENV:OGLES2/Probe W or P)",
                       ctx->n_draws / ctx->n_swaps);
        if (ctx->probe & OGLES2_PROBE_PERIODIC)
            ogles2_log("timing: per frame in draws: %lu us checks, %lu shaders, %lu textures, %lu uniforms, "
                       "%lu vertex data, %lu record, %lu indices, %lu binning list",
                       (ULONG)(ctx->stage[0] / ctx->n_swaps), (ULONG)(ctx->stage[1] / ctx->n_swaps),
                       (ULONG)(ctx->stage[2] / ctx->n_swaps), (ULONG)(ctx->stage[3] / ctx->n_swaps),
                       (ULONG)(ctx->stage[4] / ctx->n_swaps), (ULONG)(ctx->stage[5] / ctx->n_swaps),
                       (ULONG)(ctx->stage[6] / ctx->n_swaps), (ULONG)(ctx->stage[7] / ctx->n_swaps));
        if ((ctx->probe & OGLES2_PROBE_PERIODIC) && ctx->n_draws)
            ogles2_log("timing: per draw %lu uniform stream words, %lu bytes of vertex data, %lu indices",
                       (ULONG)(ctx->n_uwords / ctx->n_draws), (ULONG)(ctx->n_vbytes / ctx->n_draws),
                       (ULONG)(ctx->n_indices / ctx->n_draws));
    }
    ctx->magic = 0;
    FreeVec(ctx);
    ogles2_log_flush(); /* the caller is the application: DOS calls are fine */
}

void ogles2_aglMakeCurrent(struct OGLES2Context *ctx)
{
    /* The current context lives in the client (plan section 6.2). */
    (void)ctx;
}

GLenum ogles2_glGetError(struct OGLES2Context *ctx)
{
    GLenum e;
    if (!ogles2_context_valid(ctx))
        return GL_NO_ERROR;
    e = ctx->error;
    ctx->error = GL_NO_ERROR;
    return e;
}

const GLubyte *ogles2_glGetString(struct OGLES2Context *ctx, GLenum name)
{
    if (!ogles2_context_valid(ctx))
        return 0;
    switch (name) {
    case GL_VENDOR:
        return (const GLubyte *)"ogles2.library";
    case GL_RENDERER:
        return (const GLubyte *)ogles2_backend->renderer();
    case GL_VERSION: /* must begin "OpenGL ES 2.0" (plan section 7.10) */
        return (const GLubyte *)"OpenGL ES 2.0 ogles2.library 1.5";
    case GL_SHADING_LANGUAGE_VERSION: /* must begin "OpenGL ES GLSL ES 1.00" */
        return (const GLubyte *)"OpenGL ES GLSL ES 1.00";
    case GL_EXTENSIONS: /* the backend's (ogles2/backend.h) */
        return (const GLubyte *)ogles2_backend->caps->extensions;
    default:
        ogles2_error(ctx, GL_INVALID_ENUM);
        return 0;
    }
}

/* Generated stubs (stubs.c) call this for entries not written yet. Each name
 * is logged once; the stubs pass string literals, so the pointer identifies
 * the entry. */
void ogles2_unimplemented(struct OGLES2Context *ctx, const char *name)
{
    static const char *seen[64];
    static ULONG nseen;
    ULONG i;
    BOOL first = TRUE;

    ogles2_error(ogles2_context_valid(ctx) ? ctx : 0, GL_INVALID_OPERATION);
    Forbid();
    for (i = 0; i < nseen; i++)
        if (seen[i] == name)
            first = FALSE;
    if (first && nseen < 64)
        seen[nseen++] = name;
    Permit();
    if (first)
        ogles2_log("not implemented yet: %s", (ULONG)name);
}
