/*
 * Framebuffer and renderbuffer objects (plan section 7.7, M5): names,
 * binding, attachments, completeness (GLES 2.0 4.4.5) and queries, and what
 * a job needs to render into one (ogles2_fbo_target) or glReadPixels to read
 * from one.
 *
 * - Colour images: a texture level (or cube face), or a colour renderbuffer,
 *   whose storage is a texture of its own (texture.c, ogles2_texture_hidden).
 *   The job stores straight into the level's own layout (Mesa's
 *   store_general), so the result is sampled as it is; the texture's RAM
 *   copy is read back only when something needs it (texture.c, sync).
 * - Depth and stencil: renderbuffers, DEPTH_COMPONENT16, STENCIL_INDEX8 and,
 *   OES_packed_depth_stencil, DEPTH24_STENCIL8. Only the GPU reads them, so
 *   they are laid out as the GPU likes, UIF without XOR, padded as Mesa pads
 *   a UIF level (job.c's depth save does the same). Every job stores them and
 *   the next loads them. And depth textures (OES_depth_texture; a
 *   DEPTH_STENCIL_OES one for both): the job stores into the level's own
 *   layout, as for colour, and the TMU samples it from there.
 * - No Y flip: GL's row 0 is the image's row 0, which is what sampling the
 *   texture later expects (plan 7.11).
 * - Jobs, v1: one open job per context; drawing into another framebuffer
 *   renders the open one first (job.c, ogles2_job_begin).
 * - Deleting a texture or renderbuffer detaches it from the deleting
 *   context's bound framebuffer only (GLES 2.0 4.4.3); attached to another,
 *   it lives on without its name until its last attachment goes (both count
 *   the attachment points that refer to them).
 */
#include <exec/memory.h>
#include <proto/exec.h>
#include <string.h>
#include "ogles2_internal.h"
#include "backend.h"
#include "v3d_types.h"

#ifndef GL_RGB8_OES
#define GL_RGB8_OES  0x8051 /* OES_rgb8_rgba8 */
#define GL_RGBA8_OES 0x8058
#endif
#ifndef GL_BGRA_EXT
#define GL_BGRA_EXT  0x80E1 /* EXT_texture_format_BGRA8888 */
#endif
#ifndef GL_BGRA8_EXT
#define GL_BGRA8_EXT 0x93A1
#endif
#ifndef GL_RGBA16F_EXT
#define GL_RGBA16F_EXT 0x881A /* EXT_color_buffer_half_float */
#define GL_RGB16F_EXT  0x881B
#endif
#ifndef GL_R16F_EXT
#define GL_R16F_EXT  0x822D
#define GL_RG16F_EXT 0x822F
#endif
#ifndef GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE_EXT
#define GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE_EXT 0x8211
#define GL_UNSIGNED_NORMALIZED_EXT                   0x8C17
#endif
#ifndef GL_DEPTH24_STENCIL8_OES
#define GL_DEPTH24_STENCIL8_OES 0x88F0 /* OES_packed_depth_stencil */
#endif

/* Attachment points: colour 0..3 (EXT_draw_buffers, NV_fbo_color_attachments),
 * then depth and stencil. */
#define ATT_COLOR   0
#define ATT_DEPTH   OGLES2_MAX_DRAW_BUFFERS
#define ATT_STENCIL (OGLES2_MAX_DRAW_BUFFERS + 1)
#define NATT        (OGLES2_MAX_DRAW_BUFFERS + 2)

struct OGLES2Renderbuffer
{
    GLuint name;
    BOOL bound_once;
    GLenum format;              /* GL_RGBA4 until storage is given (GLES 2.0 table 6.23) */
    UWORD w, h;
    struct OGLES2Texture *color; /* a colour format's storage */
    v3d_mem mem;                /* a depth or stencil format's, GPU only */
    ULONG base, ub, bytes;      /* 4096-aligned image; padded height in UIF blocks; size */
    UBYTE cpp;
    UWORD refs;                 /* framebuffer attachment points that refer to it */
    BOOL orphan;                /* deleted while attached: freed with the last of them */
    /* A backend with one image for depth and stencil (rb_stencil_copy): */
    struct OGLES2Renderbuffer *zs_in;  /* a stencil's values are in this depth one's image (0: its own) */
    struct OGLES2Renderbuffer *held, *held_next; /* the stencils whose values are in this one's */
    BOOL s_valid;               /* a job has used this stencil since its storage was given */
};

struct OGLES2Attachment
{
    GLenum type;                /* GL_NONE, GL_TEXTURE, GL_RENDERBUFFER */
    struct OGLES2Texture *tex;
    UBYTE face, level;
    struct OGLES2Renderbuffer *rb;
};

struct OGLES2Framebuffer
{
    GLuint name;
    BOOL bound_once;
    UBYTE discarded;            /* OGLES2_DISCARD_*: undefined, the next job need not load them */
    struct OGLES2Attachment att[NATT];
    GLenum draw_buf[OGLES2_MAX_DRAW_BUFFERS]; /* glDrawBuffersEXT: COLOR_ATTACHMENTi or NONE */
    v3d_mem pool_alloc, pool_state; /* tile pools of its own when bigger than the context's */
    ULONG pool_tiles;
    BOOL want_own_pools;            /* job.c's queue: pools of its own from its next job on */
    ULONG complete_gen;             /* fb_gen when last found complete (ogles2_fb_ready); 0: not yet */
};

/* A count of the changes a framebuffer object's completeness and the
 * context's fb_* fields depend on: any framebuffer's attachments and draw
 * buffers, any renderbuffer's storage, and the images of a texture attached
 * anywhere (texture.c). While it stays, a complete object is not checked
 * again at every draw (ogles2_fb_ready; ogles3's 2f97b56: about 3 us a
 * draw). One count for all contexts and tasks: a lost increment of two at
 * once still changes it. */
static ULONG fb_gen = 1;

void ogles2_fbo_changed(void)
{
    fb_gen++;
}

struct OGLES2FboState
{
    struct OGLES2Framebuffer **fbs;  /* the context's own (GLES 2.0: not shared) */
    GLuint nfbs;
    struct OGLES2Share *sh;          /* the renderbuffers: sh->rbs, sh->nrbs (share.c) */
    struct OGLES2Renderbuffer *rb_bound;
    BOOL warned_incomplete;
    struct OGLES2FarName *far_fb;    /* fbs' names past OGLES2_NEAR_NAMES (share.c) */
    struct OGLES2Framebuffer *copy_fb; /* glCopyTex*'s target on the GPU (copy.c): never named */
};

static struct OGLES2FboState *fs_get(struct OGLES2Context *ctx)
{
    if (!ctx->fbo && (ctx->fbo = AllocVec(sizeof(struct OGLES2FboState), MEMF_ANY | MEMF_CLEAR)))
        ctx->fbo->sh = ctx->share;
    return ctx->fbo;
}

/* Makes `name` an index of a name table of `*n` pointers. */
static BOOL table_room(void ***tab, GLuint *n, GLuint name)
{
    GLuint nn, j;
    void **t;
    if (name < *n)
        return TRUE;
    nn = *n ? *n : 16;
    while (nn <= name)
        nn *= 2;
    if (!(t = AllocVec(nn * sizeof(void *), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    for (j = 0; j < *n; j++)
        t[j] = (*tab)[j];
    if (*tab)
        FreeVec(*tab);
    *tab = t;
    *n = nn;
    return TRUE;
}

static struct OGLES2Framebuffer *fb_by_name(struct OGLES2FboState *fs, GLuint name)
{
    GLuint slot = name ? ogles2_name_slot(&fs->far_fb, name, FALSE) : OGLES2_NO_SLOT;
    return slot < fs->nfbs ? fs->fbs[slot] : 0;
}

static struct OGLES2Renderbuffer *rb_by_name(struct OGLES2FboState *fs, GLuint name)
{
    GLuint slot = name ? ogles2_name_slot(&fs->sh->far_rb, name, FALSE) : OGLES2_NO_SLOT;
    return slot < fs->sh->nrbs ? fs->sh->rbs[slot] : 0;
}

/* ---- renderbuffer storage ---- */

/* A stencil's values leave the depth renderbuffer that holds them. */
static void stencil_unhold(struct OGLES2Renderbuffer *s)
{
    struct OGLES2Renderbuffer **p;
    if (!s->zs_in)
        return;
    for (p = &s->zs_in->held; *p; p = &(*p)->held_next)
        if (*p == s) {
            *p = s->held_next;
            break;
        }
    s->zs_in = s->held_next = 0;
}

static void stencil_copy(const struct OGLES2Renderbuffer *from, const struct OGLES2Renderbuffer *to)
{
    if (from->base && to->base && from->w == to->w && from->h == to->h)
        ogles2_backend->rb_stencil_copy(from->base, to->base, from->bytes < to->bytes ? from->bytes : to->bytes);
}

/* The stencils in rb's image go to their own (no render of rb runs: the callers
 * made sure), as it is reused or its storage goes. */
static void stencils_out(struct OGLES2Renderbuffer *rb)
{
    while (rb->held) {
        struct OGLES2Renderbuffer *s = rb->held;
        stencil_copy(rb, s);
        stencil_unhold(s);
    }
}

/* A job is about to use stencil renderbuffer s with depth renderbuffer d (0: none).
 * On a backend with one image for both, s's values must be in d's (fbo_vc4.c);
 * they follow when the pair changes: a depth renderbuffer recreated keeps the
 * stencil's values (GLES 2.0: the attachments are separate images; dEQP
 * fbo.render.recreate_depthbuffer.rebind_*). The first job has none to move. */
static void stencil_home(struct OGLES2Context *ctx, struct OGLES2Renderbuffer *s, struct OGLES2Renderbuffer *d)
{
    struct OGLES2Renderbuffer *cur = s->zs_in ? s->zs_in : s, *want = d ? d : s;
    BOOL valid = s->s_valid;
    s->s_valid = TRUE;
    if (cur == want)
        return;
    ogles2_job_finish(ctx); /* the last render may have written them */
    if (d)
        stencils_out(d);
    if (valid)
        stencil_copy(cur, want);
    stencil_unhold(s);
    if (d) {
        s->zs_in = d;
        s->held_next = d->held;
        d->held = s;
    }
}

static void rb_free_storage(struct OGLES2Context *ctx, struct OGLES2Renderbuffer *rb)
{
    stencils_out(rb);
    stencil_unhold(rb);
    rb->s_valid = FALSE;
    if (rb->color)
        ogles2_texture_hidden_free(ctx, rb->color);
    rb->color = 0;
    if (rb->mem.hostptr)
        ogles2_mem_free(&rb->mem);
    memset(&rb->mem, 0, sizeof(rb->mem));
    rb->base = rb->ub = rb->bytes = 0;
}

static BOOL is_depth(GLenum f)
{
    return f == GL_DEPTH_COMPONENT16 || f == GL_DEPTH24_STENCIL8_OES;
}

static BOOL is_stencil(GLenum f)
{
    return f == GL_STENCIL_INDEX8 || f == GL_DEPTH24_STENCIL8_OES;
}

/* EXT_color_buffer_half_float's renderbuffer formats: each stored as an
 * RGBA half-float texture, the components the format lacks masked when
 * read (ogles2_fbo_read). */
static BOOL is_half(GLenum f)
{
    return f == GL_RGBA16F_EXT || f == GL_RGB16F_EXT || f == GL_RG16F_EXT || f == GL_R16F_EXT;
}

static BOOL is_color(GLenum f)
{
    /* BGRA_EXT and BGRA8_EXT (EXT_texture_format_BGRA8888) are kept as RGBA8;
     * the 16F ones (EXT_color_buffer_half_float) as RGBA16F. */
    return f == GL_RGBA4 || f == GL_RGB5_A1 || f == GL_RGB565 || f == GL_RGB8_OES || f == GL_RGBA8_OES ||
           f == GL_BGRA_EXT || f == GL_BGRA8_EXT || is_half(f);
}


/* ---- the job of the framebuffer an attachment change touches ---- */

/* The open job draws into fb: render it before fb changes; and a running
 * render into an object finishes first (M6 overlap). */
static void before_fb_change(struct OGLES2Context *ctx, struct OGLES2Framebuffer *fb)
{
    fb_gen++;
    if (ctx->job_open && ctx->job_fb == fb && fb)
        ogles2_job_flush(ctx, FALSE);
    if (ctx->pend && (ctx->pend_fb || (ctx->pp_active && ctx->pp_fb))) /* either render into an object */
        ogles2_job_finish(ctx);
}

/* The open job draws into a framebuffer that uses rb. */
static void before_rb_change(struct OGLES2Context *ctx, struct OGLES2Renderbuffer *rb)
{
    struct OGLES2Framebuffer *fb = ctx->job_fb;
    int a;
    fb_gen++;
    if (ctx->pend && (ctx->pend_fb || (ctx->pp_active && ctx->pp_fb)))
        ogles2_job_finish(ctx);
    if (!ctx->job_open || !fb)
        return;
    for (a = 0; a < NATT; a++)
        if (fb->att[a].type == GL_RENDERBUFFER && fb->att[a].rb == rb) {
            ogles2_job_flush(ctx, FALSE);
            ogles2_job_finish(ctx);
            return;
        }
}

/* fb draws into texture t: a colour image (a renderbuffer's own
 * included), or a depth texture. */
static BOOL draws_into(const struct OGLES2Framebuffer *fb, const struct OGLES2Texture *t)
{
    int a;
    if (!fb)
        return FALSE;
    for (a = 0; a < NATT; a++)
        if ((fb->att[a].type == GL_TEXTURE && fb->att[a].tex == t) ||
            (a < ATT_DEPTH && fb->att[a].type == GL_RENDERBUFFER && fb->att[a].rb && fb->att[a].rb->color == t))
            return TRUE;
    return FALSE;
}

void ogles2_fbo_texture_changing(struct OGLES2Context *ctx, struct OGLES2Texture *t)
{
    if (ctx->job_open && draws_into(ctx->job_fb, t))
        ogles2_job_flush(ctx, FALSE);
    if (ctx->pend && (draws_into(ctx->pend_fb, t) || (ctx->pp_active && draws_into(ctx->pp_fb, t))))
        ogles2_job_finish(ctx); /* a running render writes it */
}

/* A deleted renderbuffer's memory goes: the jobs that use it rendered first
 * (`now`: at aglDestroyContext, they are finished). */
static void rb_destroy(struct OGLES2Context *ctx, struct OGLES2Renderbuffer *rb, BOOL now)
{
    struct OGLES2Context *m;
    if (!now)
        for (m = ctx->share->first; m; m = m->share_next)
            before_rb_change(m, rb);
    rb_free_storage(ctx, rb);
    FreeVec(rb);
}

/* An attachment point lets go of its image; an orphan goes with its last. */
static void att_clear(struct OGLES2Context *ctx, struct OGLES2Attachment *at, BOOL now)
{
    fb_gen++;
    if (at->type == GL_TEXTURE && at->tex) {
        ogles2_texture_detach(ctx, at->tex, now);
    } else if (at->type == GL_RENDERBUFFER && at->rb) {
        struct OGLES2Renderbuffer *rb = at->rb;
        if (rb->refs)
            rb->refs--;
        if (!rb->refs && rb->orphan)
            rb_destroy(ctx, rb, now);
    }
    memset(at, 0, sizeof(*at));
}

/* glDeleteTextures: detached from the bound framebuffer, which renders first. */
void ogles2_fbo_texture_deleted(struct OGLES2Context *ctx, struct OGLES2Texture *t)
{
    struct OGLES2Framebuffer *fb = ctx->draw_fb;
    int a;
    if (!ctx->fbo)
        return;
    fb_gen++;
    ogles2_fbo_texture_changing(ctx, t);
    if (!fb)
        return;
    for (a = 0; a < NATT; a++)
        if (fb->att[a].type == GL_TEXTURE && fb->att[a].tex == t) {
            before_fb_change(ctx, fb);
            att_clear(ctx, &fb->att[a], FALSE);
        }
    ogles2_fb_update(ctx);
}

static GLenum status_of(struct OGLES2Framebuffer *fb);

/* glCopyTexImage2D and glCopyTexSubImage2D on the GPU (copy.c): an object
 * of the context's own, never named or bound by the application, its colour
 * attachment 0 the level the copy draws into. The attachment holds the
 * texture, as any does, until a copy into another level or
 * aglDestroyContext; the job or render of a copy into the old one is
 * rendered first. */
struct OGLES2Framebuffer *ogles2_fbo_copy_target(struct OGLES2Context *ctx, struct OGLES2Texture *t, int face,
                                                 int level)
{
    struct OGLES2FboState *fs = fs_get(ctx);
    struct OGLES2Framebuffer *fb;
    struct OGLES2Attachment *at;
    if (!fs)
        return 0;
    if (!(fb = fs->copy_fb)) {
        if (!(fb = AllocVec(sizeof(*fb), MEMF_ANY | MEMF_CLEAR)))
            return 0;
        fb->draw_buf[0] = GL_COLOR_ATTACHMENT0;
        fs->copy_fb = fb;
    }
    at = &fb->att[ATT_COLOR];
    if (at->type == GL_TEXTURE && at->tex == t && at->face == face && at->level == level)
        return status_of(fb) == GL_FRAMEBUFFER_COMPLETE ? fb : 0;
    before_fb_change(ctx, fb);
    ogles2_texture_attach(t); /* first: the same texture again must not free an orphan */
    att_clear(ctx, at, FALSE);
    at->type = GL_TEXTURE;
    at->tex = t;
    at->face = (UBYTE)face;
    at->level = (UBYTE)level;
    return status_of(fb) == GL_FRAMEBUFFER_COMPLETE ? fb : 0; /* no GL error: the CPU copies then */
}

/* The bound framebuffer's colour image for glCopyTex* on the GPU (copy.c):
 * a texture level or a colour renderbuffer's own texture; FALSE without. */
BOOL ogles2_fbo_color_image(struct OGLES2Context *ctx, struct OGLES2Texture **t, int *face, int *level)
{
    const struct OGLES2Attachment *c;
    if (!ctx->draw_fb)
        return FALSE;
    c = &ctx->draw_fb->att[ATT_COLOR];
    if (c->type == GL_TEXTURE) {
        *t = c->tex;
        *face = c->face;
        *level = c->level;
        return TRUE;
    }
    if (c->type == GL_RENDERBUFFER && c->rb->color) {
        *t = c->rb->color;
        *face = *level = 0;
        return TRUE;
    }
    return FALSE;
}

/* ---- names and binding ---- */

void ogles2_glGenFramebuffers(struct OGLES2Context *ctx, GLsizei n, GLuint *framebuffers)
{
    struct OGLES2FboState *fs;
    GLsizei k;
    GLuint i = 1;
    if (!ogles2_context_valid(ctx))
        return;
    if (n < 0) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!(fs = fs_get(ctx))) {
        ogles2_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    for (k = 0; k < n; k++) {
        struct OGLES2Framebuffer *fb;
        while (i < fs->nfbs && fs->fbs[i])
            i++;
        if (i >= OGLES2_NEAR_NAMES || !table_room((void ***)&fs->fbs, &fs->nfbs, i) ||
            !(fb = AllocVec(sizeof(*fb), MEMF_ANY | MEMF_CLEAR))) {
            ogles2_error(ctx, GL_OUT_OF_MEMORY);
            return;
        }
        fb->name = i;
        fb->draw_buf[0] = GL_COLOR_ATTACHMENT0;
        fs->fbs[i] = fb;
        if (framebuffers)
            framebuffers[k] = i;
    }
}

void ogles2_glGenRenderbuffers(struct OGLES2Context *ctx, GLsizei n, GLuint *renderbuffers)
{
    struct OGLES2FboState *fs;
    GLsizei k;
    GLuint i = 1;
    if (!ogles2_context_valid(ctx))
        return;
    if (n < 0) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!(fs = fs_get(ctx))) {
        ogles2_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    for (k = 0; k < n; k++) {
        struct OGLES2Renderbuffer *rb;
        while (i < fs->sh->nrbs && fs->sh->rbs[i])
            i++;
        if (i >= OGLES2_NEAR_NAMES || !table_room((void ***)&fs->sh->rbs, &fs->sh->nrbs, i) ||
            !(rb = AllocVec(sizeof(*rb), MEMF_ANY | MEMF_CLEAR))) {
            ogles2_error(ctx, GL_OUT_OF_MEMORY);
            return;
        }
        rb->name = i;
        rb->format = GL_RGBA4;
        fs->sh->rbs[i] = rb;
        if (renderbuffers)
            renderbuffers[k] = i;
    }
}

static void fb_free(struct OGLES2Framebuffer *fb)
{
    if (fb->pool_alloc.hostptr)
        ogles2_mem_free(&fb->pool_alloc);
    if (fb->pool_state.hostptr)
        ogles2_mem_free(&fb->pool_state);
    FreeVec(fb);
}

void ogles2_glBindFramebuffer(struct OGLES2Context *ctx, GLenum target, GLuint framebuffer)
{
    struct OGLES2FboState *fs;
    struct OGLES2Framebuffer *fb = 0;
    if (!ogles2_context_valid(ctx))
        return;
    if (target != GL_FRAMEBUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!(fs = fs_get(ctx))) {
        ogles2_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    if (framebuffer) {
        /* GLES2 lets a program bind a name glGenFramebuffers did not return. */
        if (!(fb = fb_by_name(fs, framebuffer))) {
            GLuint slot = ogles2_name_slot(&fs->far_fb, framebuffer, TRUE);
            if (slot == OGLES2_NO_SLOT || !table_room((void ***)&fs->fbs, &fs->nfbs, slot) ||
                !(fb = AllocVec(sizeof(*fb), MEMF_ANY | MEMF_CLEAR))) {
                ogles2_name_forget(&fs->far_fb, framebuffer);
                ogles2_error(ctx, GL_OUT_OF_MEMORY);
                return;
            }
            fb->name = framebuffer;
            fb->draw_buf[0] = GL_COLOR_ATTACHMENT0;
            fs->fbs[slot] = fb;
        }
        fb->bound_once = TRUE;
    }
    /* The open job is rendered when something is drawn into the other
     * framebuffer (ogles2_job_begin), not here: binding back and forth
     * without drawing costs nothing. */
    ctx->draw_fb = fb;
    ogles2_fb_update(ctx);
}

void ogles2_glBindRenderbuffer(struct OGLES2Context *ctx, GLenum target, GLuint renderbuffer)
{
    struct OGLES2FboState *fs;
    struct OGLES2Renderbuffer *rb = 0;
    if (!ogles2_context_valid(ctx))
        return;
    if (target != GL_RENDERBUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!(fs = fs_get(ctx))) {
        ogles2_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    if (renderbuffer && !(rb = rb_by_name(fs, renderbuffer))) {
        GLuint slot = ogles2_name_slot(&fs->sh->far_rb, renderbuffer, TRUE);
        if (slot == OGLES2_NO_SLOT || !table_room((void ***)&fs->sh->rbs, &fs->sh->nrbs, slot) ||
            !(rb = AllocVec(sizeof(*rb), MEMF_ANY | MEMF_CLEAR))) {
            ogles2_name_forget(&fs->sh->far_rb, renderbuffer);
            ogles2_error(ctx, GL_OUT_OF_MEMORY);
            return;
        }
        rb->name = renderbuffer;
        rb->format = GL_RGBA4;
        fs->sh->rbs[slot] = rb;
    }
    if (rb)
        rb->bound_once = TRUE;
    fs->rb_bound = rb;
}

void ogles2_glDeleteFramebuffers(struct OGLES2Context *ctx, GLsizei n, const GLuint *framebuffers)
{
    struct OGLES2FboState *fs;
    GLsizei k;
    int a;
    if (!ogles2_context_valid(ctx))
        return;
    ogles2_labels_forget(ctx, GL_FRAMEBUFFER, n, framebuffers); /* KHR_debug's labels of the names */
    if (n < 0) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!(fs = ctx->fbo) || !framebuffers)
        return;
    for (k = 0; k < n; k++) {
        struct OGLES2Framebuffer *fb = fb_by_name(fs, framebuffers[k]);
        if (!fb)
            continue;
        before_fb_change(ctx, fb); /* what was drawn into it is rendered */
        if (ctx->job_fb == fb)
            ctx->job_fb = 0;
        if (ctx->draw_fb == fb) {   /* GLES 2.0 4.4.1: as if 0 were bound */
            ctx->draw_fb = 0;
            ogles2_fb_update(ctx);
        }
        for (a = 0; a < NATT; a++)
            att_clear(ctx, &fb->att[a], FALSE);
        fs->fbs[ogles2_name_slot(&fs->far_fb, fb->name, FALSE)] = 0;
        ogles2_name_forget(&fs->far_fb, fb->name);
        fb_free(fb);
    }
}

void ogles2_glDeleteRenderbuffers(struct OGLES2Context *ctx, GLsizei n, const GLuint *renderbuffers)
{
    struct OGLES2FboState *fs;
    struct OGLES2Context *m;
    struct OGLES2Framebuffer *fb;
    GLsizei k;
    int a;
    if (!ogles2_context_valid(ctx))
        return;
    ogles2_labels_forget(ctx, GL_RENDERBUFFER, n, renderbuffers); /* KHR_debug's labels of the names */
    if (n < 0) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!(fs = fs_get(ctx)) || !renderbuffers)
        return;
    for (k = 0; k < n; k++) {
        struct OGLES2Renderbuffer *rb = rb_by_name(fs, renderbuffers[k]);
        if (!rb)
            continue;
        /* Every member of the share group unbinds it; it is detached from
         * this context's bound framebuffer (rendered first). Attached to
         * another, it lives on without its name (GLES 2.0 4.4.3). */
        for (m = ctx->share->first; m; m = m->share_next)
            if (m->fbo && m->fbo->rb_bound == rb)
                m->fbo->rb_bound = 0;
        if ((fb = ctx->draw_fb))
            for (a = 0; a < NATT; a++)
                if (fb->att[a].type == GL_RENDERBUFFER && fb->att[a].rb == rb) {
                    before_fb_change(ctx, fb);
                    att_clear(ctx, &fb->att[a], FALSE);
                }
        fs->sh->rbs[ogles2_name_slot(&fs->sh->far_rb, rb->name, FALSE)] = 0;
        ogles2_name_forget(&fs->sh->far_rb, rb->name);
        if (rb->refs)
            rb->orphan = TRUE;
        else
            rb_destroy(ctx, rb, FALSE);
    }
    for (m = ctx->share->first; m; m = m->share_next)
        ogles2_fb_update(m);
}

GLboolean ogles2_glIsFramebuffer(struct OGLES2Context *ctx, GLuint framebuffer)
{
    struct OGLES2Framebuffer *fb;
    if (!ogles2_context_valid(ctx) || !ctx->fbo)
        return GL_FALSE;
    fb = fb_by_name(ctx->fbo, framebuffer);
    return fb && fb->bound_once ? GL_TRUE : GL_FALSE;
}

GLboolean ogles2_glIsRenderbuffer(struct OGLES2Context *ctx, GLuint renderbuffer)
{
    struct OGLES2FboState *fs;
    struct OGLES2Renderbuffer *rb;
    if (!ogles2_context_valid(ctx) || !(fs = fs_get(ctx))) /* the share group's: another context may have made it */
        return GL_FALSE;
    rb = rb_by_name(fs, renderbuffer);
    return rb && rb->bound_once ? GL_TRUE : GL_FALSE;
}

void ogles2_glRenderbufferStorage(struct OGLES2Context *ctx, GLenum target, GLenum internalformat,
                                  GLsizei width, GLsizei height)
{
    struct OGLES2FboState *fs;
    struct OGLES2Renderbuffer *rb;
    BOOL ok = TRUE;
    if (!ogles2_context_valid(ctx) || !(fs = fs_get(ctx)))
        return;
    if (target != GL_RENDERBUFFER ||
        !(is_color(internalformat) || is_depth(internalformat) || is_stencil(internalformat))) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (width < 0 || height < 0 || width > ogles2_backend->caps->max_viewport ||
        height > ogles2_backend->caps->max_viewport) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!(rb = fs->rb_bound)) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    {
        struct OGLES2Context *m; /* any member's job that uses it, first */
        for (m = ctx->share->first; m; m = m->share_next)
            before_rb_change(m, rb);
    }
    rb_free_storage(ctx, rb);
    rb->format = internalformat;
    rb->w = (UWORD)width;
    rb->h = (UWORD)height;
    if (width && height && ctx->v3d) {
        if (is_color(internalformat)) {
            GLenum f = internalformat == GL_RGB565 || internalformat == GL_RGB8_OES ? GL_RGB : GL_RGBA;
            /* VC4 (device 21) stores colour as RGBA8888 or RGB565 only: its
             * RGBA4 and RGB5_A1 renderbuffers are RGBA8 (more precision, as
             * GL allows; the size queries still answer from the format) */
            BOOL wide = ogles2_backend->device == 21 && (internalformat == GL_RGBA4 || internalformat == GL_RGB5_A1);
            GLenum ty = wide                          ? GL_UNSIGNED_BYTE
                      : internalformat == GL_RGBA4    ? GL_UNSIGNED_SHORT_4_4_4_4
                      : internalformat == GL_RGB5_A1  ? GL_UNSIGNED_SHORT_5_5_5_1
                      : internalformat == GL_RGB565   ? GL_UNSIGNED_SHORT_5_6_5
                      : is_half(internalformat)       ? GL_HALF_FLOAT_OES
                                                      : GL_UNSIGNED_BYTE;
            ok = (rb->color = ogles2_texture_hidden(ctx, (UWORD)width, (UWORD)height, f, ty)) != 0;
        } else {
            ok = ogles2_backend->rb_zs_storage(rb->format, rb->w, rb->h, &rb->mem, &rb->base, &rb->ub, &rb->bytes, &rb->cpp);
        }
    }
    if (!ok) {
        rb->w = rb->h = 0;
        ogles2_error(ctx, GL_OUT_OF_MEMORY);
    }
    ogles2_fb_update(ctx);
}

/* ---- attachments ---- */

static int attachment_index(GLenum attachment)
{
    if (attachment >= GL_COLOR_ATTACHMENT0 && attachment < GL_COLOR_ATTACHMENT0 + OGLES2_MAX_DRAW_BUFFERS)
        return ATT_COLOR + (int)(attachment - GL_COLOR_ATTACHMENT0);
    return attachment == GL_DEPTH_ATTACHMENT  ? ATT_DEPTH
         : attachment == GL_STENCIL_ATTACHMENT ? ATT_STENCIL : -1;
}

void ogles2_glFramebufferRenderbuffer(struct OGLES2Context *ctx, GLenum target, GLenum attachment,
                                      GLenum renderbuffertarget, GLuint renderbuffer)
{
    struct OGLES2FboState *fs;
    struct OGLES2Renderbuffer *rb = 0;
    struct OGLES2Attachment *at;
    int a = attachment_index(attachment);
    if (!ogles2_context_valid(ctx) || !(fs = fs_get(ctx)))
        return;
    if (target != GL_FRAMEBUFFER || a < 0 || (renderbuffer && renderbuffertarget != GL_RENDERBUFFER)) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    /* A name is an object once bound (GLES 2.0 4.4.3). */
    if (!ctx->draw_fb || (renderbuffer && (!(rb = rb_by_name(fs, renderbuffer)) || !rb->bound_once))) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    before_fb_change(ctx, ctx->draw_fb);
    at = &ctx->draw_fb->att[a];
    if (rb)
        rb->refs++; /* first: re-attaching the same one must not free an orphan */
    att_clear(ctx, at, FALSE);
    if (rb) {
        at->type = GL_RENDERBUFFER;
        at->rb = rb;
    }
    ogles2_fb_update(ctx);
}

void ogles2_glFramebufferTexture2D(struct OGLES2Context *ctx, GLenum target, GLenum attachment,
                                   GLenum textarget, GLuint texture, GLint level)
{
    struct OGLES2Texture *t = 0;
    struct OGLES2Attachment *at;
    int a = attachment_index(attachment);
    BOOL cube_face = textarget >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && textarget <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    if (!ogles2_context_valid(ctx) || !fs_get(ctx))
        return;
    if (target != GL_FRAMEBUFFER || a < 0 ||
        (texture && textarget != GL_TEXTURE_2D && textarget != GL_TEXTURE_RECTANGLE && !cube_face)) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!ctx->draw_fb) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (texture) {
        GLenum tt;
        /* GLES 2.0 4.4.3 takes level 0 only; OES_fbo_render_mipmap (offered,
         * as Mesa does) any level. */
        if (level < 0 || level > 12 || (textarget == GL_TEXTURE_RECTANGLE && level != 0)) {
            ogles2_error(ctx, GL_INVALID_VALUE);
            return;
        }
        /* The texture's own target: 2D, a rectangle (ARB_texture_rectangle),
         * or a face for a cube map. */
        if (!(t = ogles2_texture_get(ctx, texture)) || !(tt = ogles2_texture_target(t)) ||
            (cube_face ? tt != GL_TEXTURE_CUBE_MAP : tt != textarget)) {
            ogles2_error(ctx, GL_INVALID_OPERATION);
            return;
        }
    }
    before_fb_change(ctx, ctx->draw_fb);
    at = &ctx->draw_fb->att[a];
    if (t)
        ogles2_texture_attach(t); /* first: re-attaching the same one must not free an orphan */
    att_clear(ctx, at, FALSE);
    if (t) {
        at->type = GL_TEXTURE;
        at->tex = t;
        at->face = cube_face ? (UBYTE)(textarget - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0;
        at->level = (UBYTE)level;
    }
    ogles2_fb_update(ctx);
}

/* ---- EXT_discard_framebuffer ----
 * The images' contents become undefined: the open job of that framebuffer
 * does not store them, and its next job does not load them (Mesa: the
 * job's store and load masks). The default framebuffer: depth and stencil
 * are then not kept across a mid-frame flush; its colour, discarded with no
 * job of it open (a program's frame start, after the swap), is not loaded
 * by its next job (job.c): a frame that draws every pixel saves reading the
 * whole picture into the tiles. aglSwapBuffers does the same unless the
 * context preserves its colour (frame.c, swap_preserve). Discarded while
 * its job is open, the colour is kept: that job's draws are the picture. */
void ogles2_glDiscardFramebufferEXT(struct OGLES2Context *ctx, GLenum target, GLsizei numAttachments,
                                    const GLenum *attachments)
{
    UBYTE bits = 0;
    GLsizei k;
    if (!ogles2_context_valid(ctx))
        return;
    if (target != GL_FRAMEBUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (numAttachments < 0) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    for (k = 0; k < numAttachments && attachments; k++) {
        GLenum a = attachments[k];
        if (ctx->draw_fb ? a >= GL_COLOR_ATTACHMENT0 && a < GL_COLOR_ATTACHMENT0 + OGLES2_MAX_DRAW_BUFFERS
                         : a == 0x1800 /* GL_COLOR_EXT */)
            bits |= OGLES2_DISCARD_COLOR;
        else if (ctx->draw_fb ? a == GL_DEPTH_ATTACHMENT : a == 0x1801 /* GL_DEPTH_EXT */)
            bits |= OGLES2_DISCARD_DEPTH;
        else if (ctx->draw_fb ? a == GL_STENCIL_ATTACHMENT : a == 0x1802 /* GL_STENCIL_EXT */)
            bits |= OGLES2_DISCARD_STENCIL;
        else {
            ogles2_error(ctx, GL_INVALID_ENUM);
            return;
        }
    }
    if (!ctx->draw_fb) {
        if ((bits & OGLES2_DISCARD_COLOR) && !(ctx->job_open && !ctx->job_fb))
            ctx->default_discarded |= OGLES2_DISCARD_COLOR;
        if (bits & (OGLES2_DISCARD_DEPTH | OGLES2_DISCARD_STENCIL)) {
            if (ctx->job_open && !ctx->job_fb)
                ctx->job_discard |= OGLES2_DISCARD_DEPTH | OGLES2_DISCARD_STENCIL;
            else
                ctx->zs_saved = FALSE;
        }
        return;
    }
    if (ctx->job_open && ctx->job_fb == ctx->draw_fb)
        ctx->job_discard |= bits;
    ctx->draw_fb->discarded |= bits;
}

/* ---- EXT_draw_buffers ----
 * Fragment output i goes to colour attachment i or nowhere (GL_NONE); the
 * default framebuffer takes GL_BACK or GL_NONE for output 0. The state is
 * the framebuffer's own. A change renders the open job (its render targets
 * are set when it starts). */
void ogles2_glDrawBuffersEXT(struct OGLES2Context *ctx, GLsizei n, const GLenum *bufs)
{
    struct OGLES2Framebuffer *fb = ctx ? ctx->draw_fb : 0;
    GLsizei i;
    if (!ogles2_context_valid(ctx))
        return;
    if (n < 0 || n > OGLES2_MAX_DRAW_BUFFERS) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (n && !bufs)
        return;
    for (i = 0; i < n; i++) {
        GLenum b = bufs[i];
        if (b != GL_NONE && b != GL_BACK &&
            !(b >= GL_COLOR_ATTACHMENT0 && b < GL_COLOR_ATTACHMENT0 + 16)) { /* the extension's 16 names */
            ogles2_error(ctx, GL_INVALID_ENUM);
            return;
        }
        if (fb ? b != GL_NONE && b != GL_COLOR_ATTACHMENT0 + (GLenum)i : b != GL_NONE && b != GL_BACK) {
            ogles2_error(ctx, GL_INVALID_OPERATION);
            return;
        }
    }
    if (!fb) {
        if (n != 1) {
            ogles2_error(ctx, GL_INVALID_OPERATION);
            return;
        }
        if (ctx->job_open && !ctx->job_fb && bufs[0] != ctx->default_draw_buffer)
            ctx->state_ver++; /* the write masks follow it (draw.c) */
        ctx->default_draw_buffer = bufs[0];
        ogles2_fb_update(ctx);
        return;
    }
    before_fb_change(ctx, fb);
    for (i = 0; i < OGLES2_MAX_DRAW_BUFFERS; i++)
        fb->draw_buf[i] = i < n ? bufs[i] : GL_NONE;
    ctx->state_ver++;
    ogles2_fb_update(ctx);
}

/* GL_DRAW_BUFFERi_EXT of the bound framebuffer (state.c). */
GLenum ogles2_fbo_draw_buffer(struct OGLES2Context *ctx, int i)
{
    if (i < 0 || i >= OGLES2_MAX_DRAW_BUFFERS)
        return GL_NONE;
    if (!ctx->draw_fb)
        return i == 0 ? ctx->default_draw_buffer : GL_NONE;
    return ctx->draw_fb->draw_buf[i];
}

/* job.c, at a job's start: what it need not load. */
UBYTE ogles2_fbo_take_discarded(struct OGLES2Framebuffer *fb)
{
    UBYTE b = fb->discarded;
    fb->discarded = 0;
    return b;
}

/* ---- completeness (GLES 2.0 4.4.5) ---- */

/* An attachment's image size; FALSE if it has none. */
static BOOL att_size(const struct OGLES2Attachment *at, UWORD *w, UWORD *h)
{
    GLenum f, ty;
    if (at->type == GL_RENDERBUFFER) {
        *w = at->rb->w;
        *h = at->rb->h;
        return TRUE;
    }
    return ogles2_texture_image(at->tex, at->face, at->level, w, h, &f, &ty);
}

/* An image with depth and stencil in one: a D24S8 renderbuffer, or a
 * DEPTH_STENCIL_OES texture. */
static BOOL packed(const struct OGLES2Attachment *at)
{
    UBYTE bits;
    BOOL st = FALSE;
    if (at->type == GL_RENDERBUFFER)
        return at->rb->format == GL_DEPTH24_STENCIL8_OES;
    return at->type == GL_TEXTURE && ogles2_texture_depth(at->tex, at->level, &bits, &st) && st;
}

static BOOL same_image(const struct OGLES2Attachment *a, const struct OGLES2Attachment *b)
{
    return a->type == b->type &&
           (a->type == GL_RENDERBUFFER ? a->rb == b->rb : a->tex == b->tex && a->level == b->level);
}

static GLenum status_of(struct OGLES2Framebuffer *fb)
{
    const struct OGLES2Attachment *d = &fb->att[ATT_DEPTH], *s = &fb->att[ATT_STENCIL];
    UWORD w0 = 0, h0 = 0, w, h;
    int a, n = 0;
    for (a = 0; a < NATT; a++) {
        const struct OGLES2Attachment *at = &fb->att[a];
        if (at->type == GL_NONE)
            continue;
        if (!att_size(at, &w, &h) || !w || !h)
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        if (at->type == GL_RENDERBUFFER) {
            GLenum f = at->rb->format;
            if ((a < ATT_DEPTH && !is_color(f)) || (a == ATT_DEPTH && !is_depth(f)) ||
                (a == ATT_STENCIL && !is_stencil(f)))
                return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        } else if (a < ATT_DEPTH) {
            if (!ogles2_texture_renderable(at->tex, at->face, at->level))
                return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        } else {
            /* OES_depth_texture: a depth image for the depth, and, with
             * OES_packed_depth_stencil, a depth-stencil one for the stencil. */
            UBYTE bits;
            BOOL st;
            if (!ogles2_texture_depth(at->tex, at->level, &bits, &st) || (a == ATT_STENCIL && !st))
                return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        }
        if (n++ == 0) {
            w0 = w;
            h0 = h;
        } else if (w != w0 || h != h0) {
            return GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS;
        }
    }
    if (!n)
        return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
    /* Depth and stencil: one packed image for both, or apart without a
     * packed one (D16 or a depth texture, and S8). */
    if (d->type != GL_NONE && s->type != GL_NONE && (packed(d) || packed(s)) && !same_image(d, s))
        return GL_FRAMEBUFFER_UNSUPPORTED;
    return GL_FRAMEBUFFER_COMPLETE;
}

GLenum ogles2_glCheckFramebufferStatus(struct OGLES2Context *ctx, GLenum target)
{
    if (!ogles2_context_valid(ctx))
        return 0;
    if (target != GL_FRAMEBUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return 0;
    }
    return ogles2_fb_status(ctx);
}

GLenum ogles2_fb_status(struct OGLES2Context *ctx)
{
    return ctx->draw_fb ? status_of(ctx->draw_fb) : GL_FRAMEBUFFER_COMPLETE;
}

/* The fb_* fields: the default framebuffer's, or the bound object's. */
void ogles2_fb_update(struct OGLES2Context *ctx)
{
    struct OGLES2Framebuffer *fb = ctx->draw_fb;
    int a;
    ctx->fb_made = 0; /* an object's, below: ogles2_fb_ready keeps them while fb_gen stays */
    if (!fb) {
        ctx->fb_w = (UWORD)ctx->width;
        ctx->fb_h = (UWORD)ctx->height;
        ctx->fb_flip = TRUE;
        ctx->fb_depth_bits = ctx->depth_bits;
        ctx->fb_stencil_bits = ctx->stencil_bits;
        ctx->fb_depth_format = ctx->depth_format;
        ctx->fb_draw_mask = ctx->default_draw_buffer == GL_NONE ? 0 : 1;
        ctx->fb_nrt = 1;
        return;
    }
    /* EXT_draw_buffers: the colour attachments drawn into, and the tile
     * buffer's render targets (output i goes to target i). */
    ctx->fb_draw_mask = 0;
    ctx->fb_nrt = 1;
    for (a = 0; a < OGLES2_MAX_DRAW_BUFFERS; a++)
        if (fb->draw_buf[a] != GL_NONE && fb->att[ATT_COLOR + a].type != GL_NONE) {
            ctx->fb_draw_mask |= (UBYTE)(1 << a);
            ctx->fb_nrt = (UBYTE)(a + 1);
        }
    ctx->fb_w = ctx->fb_h = 0;
    ctx->fb_flip = FALSE;
    ctx->fb_depth_bits = ctx->fb_stencil_bits = 0;
    ctx->fb_depth_format = OGLES2_DEPTH_16;
    for (a = 0; a < NATT; a++) {
        UWORD w, h;
        if (fb->att[a].type != GL_NONE && !ctx->fb_w && att_size(&fb->att[a], &w, &h)) {
            ctx->fb_w = w;
            ctx->fb_h = h;
        }
    }
    if (fb->att[ATT_DEPTH].type == GL_RENDERBUFFER) {
        GLenum f = fb->att[ATT_DEPTH].rb->format;
        if (f == GL_DEPTH_COMPONENT16) {
            ctx->fb_depth_bits = 16;
        } else if (f == GL_DEPTH24_STENCIL8_OES) {
            ctx->fb_depth_bits = 24;
            ctx->fb_depth_format = OGLES2_DEPTH_24;
        }
    }
    if (fb->att[ATT_STENCIL].type == GL_RENDERBUFFER && is_stencil(fb->att[ATT_STENCIL].rb->format)) {
        ctx->fb_stencil_bits = 8;
        if (fb->att[ATT_STENCIL].rb->format == GL_DEPTH24_STENCIL8_OES)
            ctx->fb_depth_format = OGLES2_DEPTH_24;
    }
    /* OES_depth_texture: a 16-bit depth texture is D16, a 24-bit one (and
     * a depth-stencil one) D24S8 in the tile buffer. */
    {
        UBYTE bits;
        BOOL st;
        const struct OGLES2Attachment *d = &fb->att[ATT_DEPTH], *s = &fb->att[ATT_STENCIL];
        if (d->type == GL_TEXTURE && ogles2_texture_depth(d->tex, d->level, &bits, &st)) {
            ctx->fb_depth_bits = bits;
            if (bits == 24)
                ctx->fb_depth_format = OGLES2_DEPTH_24;
        }
        if (s->type == GL_TEXTURE && ogles2_texture_depth(s->tex, s->level, &bits, &st) && st) {
            ctx->fb_stencil_bits = 8;
            ctx->fb_depth_format = OGLES2_DEPTH_24;
        }
    }
    ctx->fb_made = fb;
    ctx->fb_made_gen = fb_gen;
}

BOOL ogles2_fb_ready(struct OGLES2Context *ctx)
{
    struct OGLES2Framebuffer *fb = ctx->draw_fb;
    GLenum st;
    /* An object found complete, its fields made, and nothing changed since
     * (fb_gen): as made. Otherwise made again, and checked unless found
     * complete at this count (a rebinding: ogles2_fb_update only). */
    if (fb && fb->complete_gen == fb_gen && ctx->fb_made == fb && ctx->fb_made_gen == fb_gen)
        return TRUE;
    ogles2_fb_update(ctx);
    if (!fb)
        return TRUE;
    if (fb->complete_gen == fb_gen || (st = status_of(fb)) == GL_FRAMEBUFFER_COMPLETE) {
        fb->complete_gen = fb_gen;
        return TRUE;
    }
    ogles2_error(ctx, GL_INVALID_FRAMEBUFFER_OPERATION);
    if (ctx->fbo && !ctx->fbo->warned_incomplete) {
        ctx->fbo->warned_incomplete = TRUE;
        ogles2_log("framebuffer %ld is not complete (0x%04lx): nothing drawn or read (logged once)",
                   (ULONG)ctx->draw_fb->name, (ULONG)st);
    }
    return FALSE;
}

/* ---- the job's target (job.c) ---- */



BOOL ogles2_fbo_target(struct OGLES2Context *ctx, struct OGLES2Framebuffer *fb, BOOL surfaces,
                       struct OGLES2Target *t)
{
    const struct OGLES2Attachment *d = &fb->att[ATT_DEPTH], *s = &fb->att[ATT_STENCIL];
    struct OGLES2Framebuffer *saved = ctx->draw_fb;
    UBYTE drawn, dfmt;
    BOOL wide = FALSE;
    int i;
    memset(t, 0, sizeof(*t));
    t->want_own = (UBYTE)fb->want_own_pools;
    ctx->draw_fb = fb; /* the sizes and formats of fb, whatever is bound now */
    ogles2_fb_update(ctx);
    t->w = ctx->fb_w;
    t->h = ctx->fb_h;
    dfmt = ctx->fb_depth_format;
    drawn = ctx->fb_draw_mask;
    t->nrt = ctx->fb_nrt;
    ctx->draw_fb = saved;
    ogles2_fb_update(ctx);
    /* A half-float target drawn: the widest is 64 bits. */
    for (i = 0; i < OGLES2_MAX_DRAW_BUFFERS; i++) {
        const struct OGLES2Attachment *c = &fb->att[ATT_COLOR + i];
        if ((drawn & (1 << i)) &&
            (c->type == GL_TEXTURE ? ogles2_texture_half(c->tex, c->face, c->level)
                                   : c->type == GL_RENDERBUFFER && c->rb->color &&
                                         ogles2_texture_half(c->rb->color, 0, 0)))
            wide = TRUE;
    }
    /* The tile size, depth type and tile pools: the backend's. */
    ogles2_backend->target_layout(t, dfmt, wide);
    if (!t->w || !t->h ||
        !ogles2_backend->target_pools(ctx, &fb->pool_alloc, &fb->pool_state, &fb->pool_tiles, fb->name, t))
        return FALSE;
    if (!surfaces)
        return TRUE;
    for (i = 0; i < OGLES2_MAX_DRAW_BUFFERS; i++) {
        const struct OGLES2Attachment *c = &fb->att[ATT_COLOR + i];
        if (!(drawn & (1 << i)))
            continue;
        if (c->type == GL_TEXTURE) {
            if (!ogles2_backend->tex_surface(ctx, c->tex, c->face, c->level, &t->color[i]))
                return FALSE;
        } else if (c->type == GL_RENDERBUFFER) {
            if (!c->rb->color || !ogles2_backend->tex_surface(ctx, c->rb->color, 0, 0, &t->color[i]))
                return FALSE;
        }
        t->colors |= (UBYTE)(1 << i);
    }
    if (d->type == GL_RENDERBUFFER && d->rb->base) {
        t->has_z = TRUE;
        ogles2_backend->rb_surface(d->rb->format, d->rb->base, d->rb->ub, d->rb->bytes, FALSE, &t->z);
        t->packed_zs = d->rb->format == GL_DEPTH24_STENCIL8_OES;
    }
    if (s->type == GL_RENDERBUFFER && s->rb->base && !(t->packed_zs && s->rb == d->rb)) {
        if (s->rb->format == GL_DEPTH24_STENCIL8_OES) { /* packed, as stencil only */
            t->has_z = TRUE;
            t->packed_zs = TRUE;
            ogles2_backend->rb_surface(s->rb->format, s->rb->base, s->rb->ub, s->rb->bytes, FALSE, &t->z);
        } else {
            t->has_s = TRUE;
            ogles2_backend->rb_surface(s->rb->format, s->rb->base, s->rb->ub, s->rb->bytes, TRUE, &t->s);
            if (ogles2_backend->rb_stencil_copy && d->type != GL_TEXTURE)
                stencil_home(ctx, s->rb, d->type == GL_RENDERBUFFER && d->rb->base ? d->rb : 0);
        }
    }
    /* OES_depth_texture: the depth texture's level itself; a depth-stencil
     * texture for both is one packed image, as a D24S8 renderbuffer. */
    if (d->type == GL_TEXTURE) {
        if (!ogles2_backend->tex_zs_surface(ctx, d->tex, d->level, &t->z))
            return FALSE;
        t->has_z = TRUE;
        t->packed_zs = same_image(d, s);
    }
    if (s->type == GL_TEXTURE && !t->packed_zs) { /* a depth-stencil texture as the stencil only */
        if (!ogles2_backend->tex_zs_surface(ctx, s->tex, s->level, &t->z))
            return FALSE;
        t->has_z = TRUE;
        t->packed_zs = TRUE;
    }
    return TRUE;
}

/* job.c's queue: fb's jobs get tile pools of their own from the next one
 * on (a running render may be using the context's). TRUE the first time. */
BOOL ogles2_fbo_want_own_pools(struct OGLES2Framebuffer *fb)
{
    if (fb->want_own_pools)
        return FALSE;
    fb->want_own_pools = TRUE;
    ogles2_log("job: framebuffer %ld drawn while a render runs: tile pools of its own from its next job on, "
               "so that its jobs can be queued", fb->name);
    return TRUE;
}

void ogles2_fbo_rendered(struct OGLES2Context *ctx, struct OGLES2Framebuffer *fb)
{
    int a;
    (void)ctx;
    for (a = ATT_COLOR; a < ATT_DEPTH; a++) {
        const struct OGLES2Attachment *c = &fb->att[a];
        if (c->type == GL_TEXTURE)
            ogles2_texture_rendered(c->tex, c->face, c->level);
        else if (c->type == GL_RENDERBUFFER && c->rb->color)
            ogles2_texture_rendered(c->rb->color, 0, 0);
    }
    for (a = ATT_DEPTH; a <= ATT_STENCIL; a++) /* depth textures (OES_depth_texture) */
        if (fb->att[a].type == GL_TEXTURE)
            ogles2_texture_rendered(fb->att[a].tex, 0, fb->att[a].level);
}

BOOL ogles2_fbo_read(struct OGLES2Context *ctx, int x, int y, int w, int h, UBYTE *rgba, ULONG stride)
{
    const struct OGLES2Attachment *c = &ctx->draw_fb->att[ATT_COLOR];
    if (c->type == GL_TEXTURE)
        return ogles2_texture_read(c->tex, c->face, c->level, x, y, w, h, rgba, stride);
    if (c->type == GL_RENDERBUFFER && c->rb->color) {
        GLenum f = c->rb->format;
        int i, j;
        if (!ogles2_texture_read(c->rb->color, 0, 0, x, y, w, h, rgba, stride))
            return FALSE;
        /* A 16F format without some components (kept as RGBA16F): those
         * read as GLES reads absent ones, green and blue 0, alpha 1. */
        if (f == GL_RGB16F_EXT || f == GL_RG16F_EXT || f == GL_R16F_EXT)
            for (j = 0; j < h; j++)
                for (i = 0; i < w; i++) {
                    UBYTE *p = rgba + (ULONG)j * stride + (ULONG)i * 4;
                    if (f == GL_R16F_EXT)
                        p[1] = 0;
                    if (f != GL_RGB16F_EXT)
                        p[2] = 0;
                    p[3] = 255;
                }
        return TRUE;
    }
    return FALSE;
}

/* ---- queries ---- */

static void rb_bits(GLenum f, GLint *r, GLint *g, GLint *b, GLint *a, GLint *d, GLint *s)
{
    *r = *g = *b = *a = *d = *s = 0;
    switch (f) {
    case GL_RGBA4:   *r = *g = *b = *a = 4; break;
    case GL_RGB5_A1: *r = *g = *b = 5; *a = 1; break;
    case GL_RGB565:  *r = *b = 5; *g = 6; break;
    case GL_RGB8_OES: *r = *g = *b = 8; break;
    case GL_RGBA8_OES:
    case GL_BGRA_EXT:
    case GL_BGRA8_EXT: *r = *g = *b = *a = 8; break;
    case GL_RGBA16F_EXT: *r = *g = *b = *a = 16; break;
    case GL_RGB16F_EXT: *r = *g = *b = 16; break;
    case GL_RG16F_EXT: *r = *g = 16; break;
    case GL_R16F_EXT: *r = 16; break;
    case GL_DEPTH_COMPONENT16: *d = 16; break;
    case GL_STENCIL_INDEX8: *s = 8; break;
    case GL_DEPTH24_STENCIL8_OES: *d = 24; *s = 8; break;
    }
}

/* A texture image's colour bits. */
static void tex_bits(const struct OGLES2Attachment *at, GLint *r, GLint *g, GLint *b, GLint *a)
{
    UWORD w, h;
    GLenum f = 0, ty = 0;
    ogles2_texture_image(at->tex, at->face, at->level, &w, &h, &f, &ty);
    *r = *g = *b = 8;
    *a = f == GL_RGBA || f == GL_BGRA_EXT ? 8 : 0;
    if (ty == GL_UNSIGNED_SHORT_5_6_5) { *r = *b = 5; *g = 6; }
    if (ty == GL_UNSIGNED_SHORT_4_4_4_4) { *r = *g = *b = *a = 4; }
    if (ty == GL_UNSIGNED_SHORT_5_5_5_1) { *r = *g = *b = 5; *a = 1; }
    if (ty == GL_HALF_FLOAT_OES) { *r = *g = *b = 16; *a = f == GL_RGBA ? 16 : 0; }
}

/* EXT_color_buffer_half_float: an attachment's component type. */
static GLint component_type(const struct OGLES2Attachment *at, int a)
{
    if (a == ATT_STENCIL)
        return GL_UNSIGNED_INT; /* stencil indices (GLES 3.0's answer) */
    if (a < ATT_DEPTH &&
        (at->type == GL_TEXTURE ? ogles2_texture_half(at->tex, at->face, at->level)
                                : at->rb->color && ogles2_texture_half(at->rb->color, 0, 0)))
        return GL_FLOAT;
    return GL_UNSIGNED_NORMALIZED_EXT;
}

void ogles2_glGetRenderbufferParameteriv(struct OGLES2Context *ctx, GLenum target, GLenum pname,
                                         GLint *params)
{
    struct OGLES2Renderbuffer *rb;
    GLint bits[6];
    if (!ogles2_context_valid(ctx) || !params || !fs_get(ctx))
        return;
    if (target != GL_RENDERBUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!(rb = ctx->fbo->rb_bound)) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    rb_bits(rb->w ? rb->format : 0, &bits[0], &bits[1], &bits[2], &bits[3], &bits[4], &bits[5]);
    switch (pname) {
    case GL_RENDERBUFFER_WIDTH:           *params = rb->w; break;
    case GL_RENDERBUFFER_HEIGHT:          *params = rb->h; break;
    case GL_RENDERBUFFER_INTERNAL_FORMAT: *params = (GLint)rb->format; break;
    case GL_RENDERBUFFER_RED_SIZE:        *params = bits[0]; break;
    case GL_RENDERBUFFER_GREEN_SIZE:      *params = bits[1]; break;
    case GL_RENDERBUFFER_BLUE_SIZE:       *params = bits[2]; break;
    case GL_RENDERBUFFER_ALPHA_SIZE:      *params = bits[3]; break;
    case GL_RENDERBUFFER_DEPTH_SIZE:      *params = bits[4]; break;
    case GL_RENDERBUFFER_STENCIL_SIZE:    *params = bits[5]; break;
    default:                              ogles2_error(ctx, GL_INVALID_ENUM); break;
    }
}

void ogles2_glGetFramebufferAttachmentParameteriv(struct OGLES2Context *ctx, GLenum target,
                                                  GLenum attachment, GLenum pname, GLint *params)
{
    const struct OGLES2Attachment *at;
    int a = attachment_index(attachment);
    if (!ogles2_context_valid(ctx) || !params)
        return;
    if (target != GL_FRAMEBUFFER || a < 0) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!ctx->draw_fb) { /* GLES 2.0 6.1.13: the default framebuffer has no attachments to ask */
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    at = &ctx->draw_fb->att[a];
    if (pname == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) {
        *params = (GLint)at->type;
        return;
    }
    if (at->type == GL_NONE) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    switch (pname) {
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME:
        *params = at->type == GL_TEXTURE ? (GLint)ogles2_texture_name(at->tex) : (GLint)at->rb->name;
        return;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL:
        if (at->type == GL_TEXTURE) {
            *params = at->level;
            return;
        }
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE:
        if (at->type == GL_TEXTURE) {
            *params = ogles2_texture_target(at->tex) == GL_TEXTURE_CUBE_MAP
                          ? (GLint)(GL_TEXTURE_CUBE_MAP_POSITIVE_X + at->face) : 0;
            return;
        }
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE_EXT:
        *params = component_type(at, a);
        return;
    }
    ogles2_error(ctx, GL_INVALID_ENUM);
}

/* glGet* (state.c asks): the bindings, the limit, the draw framebuffer's bits. */
BOOL ogles2_fbo_query(struct OGLES2Context *ctx, GLenum pname, GLint *v)
{
    struct OGLES2Framebuffer *fb = ctx->draw_fb;
    GLint r = 8, g = 8, b = 8, a = 8, d, s;
    switch (pname) {
    case GL_FRAMEBUFFER_BINDING:  *v = fb ? (GLint)fb->name : 0; return TRUE;
    case GL_RENDERBUFFER_BINDING: *v = ctx->fbo && ctx->fbo->rb_bound ? (GLint)ctx->fbo->rb_bound->name : 0; return TRUE;
    case GL_MAX_RENDERBUFFER_SIZE: *v = ogles2_backend->caps->max_viewport; return TRUE;
    case GL_MAX_DRAW_BUFFERS_EXT:
    case GL_MAX_COLOR_ATTACHMENTS_EXT: *v = ogles2_backend->caps->max_draw_buffers; return TRUE;
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS:
        if (fb) {
            const struct OGLES2Attachment *c = &fb->att[ATT_COLOR];
            r = g = b = a = 0;
            if (c->type == GL_RENDERBUFFER)
                rb_bits(c->rb->format, &r, &g, &b, &a, &d, &s);
            else if (c->type == GL_TEXTURE)
                tex_bits(c, &r, &g, &b, &a);
        }
        *v = pname == GL_RED_BITS ? r : pname == GL_GREEN_BITS ? g : pname == GL_BLUE_BITS ? b : a;
        return TRUE;
    case GL_DEPTH_BITS:   ogles2_fb_update(ctx); *v = ctx->fb_depth_bits; return TRUE;
    case GL_STENCIL_BITS: ogles2_fb_update(ctx); *v = ctx->fb_stencil_bits; return TRUE;
    default:
        return FALSE;
    }
}

/* aglDestroyContext, after the last job: the framebuffers; the
 * renderbuffers with the share group's last member. */
void ogles2_fbo_free(struct OGLES2Context *ctx)
{
    struct OGLES2FboState *fs = ctx->fbo;
    struct OGLES2Share *sh = ctx->share;
    GLuint i;
    int a;
    /* The attachments let go first: an orphan they keep goes with them. */
    if (fs) {
        for (i = 1; i < fs->nfbs; i++)
            if (fs->fbs[i])
                for (a = 0; a < NATT; a++)
                    att_clear(ctx, &fs->fbs[i]->att[a], TRUE);
        if (fs->copy_fb) {
            for (a = 0; a < NATT; a++)
                att_clear(ctx, &fs->copy_fb->att[a], TRUE);
            fb_free(fs->copy_fb);
            fs->copy_fb = 0;
        }
    }
    if (sh && sh->members == 1) {
        for (i = 1; i < sh->nrbs; i++)
            if (sh->rbs[i]) {
                rb_free_storage(ctx, sh->rbs[i]);
                FreeVec(sh->rbs[i]);
            }
        if (sh->rbs)
            FreeVec(sh->rbs);
        sh->rbs = 0;
        sh->nrbs = 0;
        ogles2_names_free(&sh->far_rb);
    }
    if (!fs)
        return;
    for (i = 1; i < fs->nfbs; i++)
        if (fs->fbs[i])
            fb_free(fs->fbs[i]);
    if (fs->fbs)
        FreeVec(fs->fbs);
    ogles2_names_free(&fs->far_fb);
    FreeVec(fs);
    ctx->fbo = 0;
    ctx->draw_fb = ctx->job_fb = 0;
}

/* Probe V (vc4keys.c): colour attachment i's texture (a renderbuffer's own
 * storage), or NULL. */
const struct OGLES2Texture *ogles2_fbo_color_texture(const struct OGLES2Framebuffer *fb, int i)
{
    const struct OGLES2Attachment *c;
    if (!fb || i < 0 || i >= OGLES2_MAX_DRAW_BUFFERS)
        return NULL;
    c = &fb->att[ATT_COLOR + i];
    return c->type == GL_TEXTURE ? c->tex : c->type == GL_RENDERBUFFER ? c->rb->color : NULL;
}
