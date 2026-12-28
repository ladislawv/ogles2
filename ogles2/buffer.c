/*
 * Buffer objects (plan section 7.5): glGenBuffers, glBindBuffer,
 * glBufferData, glBufferSubData, and the GPU copies the draw path reads.
 *
 * A buffer keeps a CPU shadow in the application's byte order (the 68k's:
 * the data are typeless until a draw says how to read them). A draw that
 * sources an attribute from a buffer gets a GPU copy of the whole buffer
 * read with that attribute's layout (offset, size, type, stride), converted
 * once (byte-swapped, tightly packed at a 4-byte stride, as client arrays
 * are) and kept, up to OGLES2_BUFFER_COPIES layouts per buffer. A change of
 * part of the data (glBufferSubData) re-converts only the elements it
 * touches in each copy the open job does not use; a copy the open job uses
 * is retired with the job instead (renaming, plan 7.3), so nothing waits.
 * glBufferData and glUnmapBufferOES (OES_mapbuffer: the mapping is the
 * shadow itself) start every copy afresh. A buffer given as GL_DYNAMIC_DRAW
 * or GL_STREAM_DRAW has no copies: each draw converts the vertices it reads
 * from the shadow, as a client array's (ogles2_buffer_stream).
 * Element buffers are read from the shadow: their indices are copied per
 * draw, as client indices are.
 */
#include <exec/memory.h>
#include <proto/exec.h>
#include <stddef.h>
#include <string.h>
#include "ogles2_internal.h"
#include "backend.h"
#include "draw_private.h"
#include "convert.h"
#include "v3d_context.h"
#include "v3d_frame.h"
#include "v3d_hw.h"

#define OGLES2_BUFFER_COPIES 8

/* OES_mapbuffer (gl2ext.h) */
#ifndef GL_WRITE_ONLY_OES
#define GL_WRITE_ONLY_OES         0x88B9
#define GL_BUFFER_ACCESS_OES      0x88BB
#define GL_BUFFER_MAPPED_OES      0x88BC
#define GL_BUFFER_MAP_POINTER_OES 0x88BD
#endif

struct gpu_copy
{
    v3d_mem mem;
    ULONG serial;            /* the data serial it was made from; 0: empty */
    ULONG offset;            /* of element 0: the arrays' offset modulo their stride */
    GLint size;
    GLenum type;
    GLsizei stride;
    ULONG vertices;          /* how many it holds */
    ULONG dst_stride;
    ULONG used_job;          /* the job that last drew from it */
    ULONG elem_bytes;        /* one element as the application stores it */
    void (*convert)(UBYTE *dst, ULONG dst_stride, const UBYTE *src, ULONG src_stride, ULONG count,
                    GLint size, GLenum type); /* draw.c's, for partial updates */
};

struct OGLES2Buffer
{
    GLuint name;
    GLenum usage;
    ULONG size;
    UBYTE *data;             /* shadow, AllocVec'd; NULL while size is 0 */
    ULONG serial;            /* bumped on every change of the data */
    ULONG uid;               /* the buffer's own: no other, deleted or not, has it */
    ULONG whole_serial, *block_serial; /* the data's changes by block (ogles2_internal.h, OGLES2_BLOCK_SHIFT) */
    BOOL mapped;             /* OES_mapbuffer: glMapBufferOES handed out the shadow */
    BOOL deleted;            /* its name is gone, a vertex array object still uses it: in the group's orphans */
    BOOL bound_once;         /* a buffer object exists once bound (GLES 2.0 2.9) */
    ULONG map_offset, map_length; /* the mapping (EXT_map_buffer_range; OES_mapbuffer's: all of it) */
    GLbitfield map_access;   /* its GL_MAP_*_BIT_EXT; 0: OES_mapbuffer's */
    struct gpu_copy copy[OGLES2_BUFFER_COPIES];
    /* The usage glBufferData gave (GL_BUFFER_USAGE); `usage` is how draws
     * treat it: a static buffer changed again and again while the open job
     * reads it acts as a dynamic one for a while (busy_change), `acting`
     * then, act_job the job of its last change; the job whose use cost it
     * its copies at a change, and how often. */
    GLenum usage_given;
    BOOL acting;
    ULONG act_job, busy_job, busy_times;
    struct OGLES2Buffer *next_orphan; /* deleted: the group's next */
};

struct OGLES2BufState
{
    struct OGLES2Share *sh;               /* the buffers: sh->buf, sh->nbuf (share.c) */
    struct OGLES2Buffer *array, *element; /* GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER */
};

_Static_assert(offsetof(struct OGLES2Buffer, name) == offsetof(struct OGLES2BufferHead, name) &&
               offsetof(struct OGLES2Buffer, usage) == offsetof(struct OGLES2BufferHead, usage) &&
               offsetof(struct OGLES2Buffer, size) == offsetof(struct OGLES2BufferHead, size) &&
               offsetof(struct OGLES2Buffer, data) == offsetof(struct OGLES2BufferHead, data) &&
               offsetof(struct OGLES2Buffer, serial) == offsetof(struct OGLES2BufferHead, serial) &&
               offsetof(struct OGLES2Buffer, uid) == offsetof(struct OGLES2BufferHead, uid) &&
               offsetof(struct OGLES2Buffer, whole_serial) == offsetof(struct OGLES2BufferHead, whole_serial) &&
               offsetof(struct OGLES2Buffer, block_serial) == offsetof(struct OGLES2BufferHead, block_serial) &&
               offsetof(struct OGLES2Buffer, mapped) == offsetof(struct OGLES2BufferHead, mapped) &&
               offsetof(struct OGLES2Buffer, deleted) == offsetof(struct OGLES2BufferHead, deleted),
               "struct OGLES2Buffer starts with struct OGLES2BufferHead");

/* All of b's data changed, or its storage: a new data serial. */
static inline void changed_all(struct OGLES2Buffer *b)
{
    b->whole_serial = ++b->serial;
}

/* Bytes [off, off + len) changed (len > 0, within the buffer). */
static inline void changed(struct OGLES2Buffer *b, ULONG off, ULONG len)
{
    ULONG k, n, s = ++b->serial, *at = b->block_serial;
    if (!at) {
        b->whole_serial = s;
        return;
    }
    k = off >> OGLES2_BLOCK_SHIFT;
    n = ((off + len - 1) >> OGLES2_BLOCK_SHIFT) - k;
    at += k;
    do
        *at++ = s;
    while (n--);
}

/* The blocks of a buffer indices are scanned in (draw.c, range_find). Zeros
 * are no change after whole_serial. */
void ogles2_buffer_blocks(struct OGLES2Buffer *b)
{
    if (b->block_serial || !b->size)
        return;
    b->block_serial = AllocVec((((b->size - 1) >> OGLES2_BLOCK_SHIFT) + 1) * sizeof(ULONG), MEMF_ANY | MEMF_CLEAR);
    if (b->block_serial)
        b->whole_serial = b->serial;
}

static void free_blocks(struct OGLES2Buffer *b)
{
    if (b->block_serial)
        FreeVec(b->block_serial);
    b->block_serial = 0;
}

static struct OGLES2BufState *bs_get(struct OGLES2Context *ctx)
{
    if (!ctx->buf && (ctx->buf = AllocVec(sizeof(struct OGLES2BufState), MEMF_ANY | MEMF_CLEAR)))
        ctx->buf->sh = ctx->share;
    return ctx->buf;
}

/* Frees a GPU copy now, or after the job that reads it: an open one, or one
 * still running, of any member of the share group. */
static void drop_copy(struct OGLES2Context *ctx, struct gpu_copy *c)
{
    if (!c->mem.hostptr)
        return;
    ogles2_share_defer_free(ctx, c->used_job, &c->mem);
    memset(c, 0, sizeof(*c));
}

static void drop_copies(struct OGLES2Context *ctx, struct OGLES2Buffer *b)
{
    int k;
    for (k = 0; k < OGLES2_BUFFER_COPIES; k++)
        drop_copy(ctx, &b->copy[k]);
}

/* b no longer acts as a dynamic buffer (busy_change). */
static void act_end(struct OGLES2Share *sh, struct OGLES2Buffer *b)
{
    UBYTE i;
    b->acting = FALSE;
    b->usage = b->usage_given;
    b->busy_times = 0;
    for (i = 0; sh && i < sh->nacting; i++)
        if (sh->acting[i] == b) {
            sh->acting[i] = sh->acting[--sh->nacting];
            break;
        }
}

/* A change cost b copies that job `busy` still reads. The second time in one
 * job: each such change costs the next draw the conversion of the whole
 * buffer (128 bytes of 96 KB before each draw: 158 us a draw, a dynamic
 * buffer 8; tests/perf/apibench, 2026-12-28). From now on draws take the
 * vertices and indices they read from its data, as from a dynamic one's. */
static void busy_change(struct OGLES2Context *ctx, struct OGLES2Buffer *b, ULONG busy)
{
    struct OGLES2Share *sh = ctx->share;
    b->busy_times = b->busy_job == busy ? b->busy_times + 1 : 1;
    b->busy_job = busy;
    if (b->busy_times < 2 || !sh || sh->nacting >= sizeof(sh->acting) / sizeof(sh->acting[0]))
        return;
    sh->acting[sh->nacting++] = b;
    drop_copies(ctx, b);
    b->usage = GL_DYNAMIC_DRAW;
    b->acting = TRUE;
    b->act_job = ctx->job_serial;
}

/* A job has begun (job.c): the buffers not changed for the last few are
 * static ones again, their copies kept. */
void ogles2_buffers_quiet(struct OGLES2Context *ctx)
{
    struct OGLES2Share *sh = ctx->share;
    UBYTE i = 0;
    while (sh && i < sh->nacting)
        if (ctx->job_serial - sh->acting[i]->act_job > 8)
            act_end(sh, sh->acting[i]); /* the last one takes its place */
        else
            i++;
}

static void free_buffer(struct OGLES2Context *ctx, struct OGLES2Buffer *b)
{
    if (b->acting)
        act_end(ctx->share, b);
    drop_copies(ctx, b);
    free_blocks(b);
    if (b->data)
        FreeVec(b->data);
    FreeVec(b);
}

/* aglDestroyContext (its jobs finished): the bindings; the buffers with the
 * share group's last member. */
void ogles2_buffers_free(struct OGLES2Context *ctx)
{
    struct OGLES2BufState *bs = ctx->buf;
    struct OGLES2Share *sh = ctx->share;
    GLuint i;
    if (sh && sh->members == 1) {
        for (i = 1; i < sh->nbuf; i++)
            if (sh->buf[i])
                free_buffer(ctx, sh->buf[i]);
        if (sh->buf)
            FreeVec(sh->buf);
        sh->buf = 0;
        sh->nbuf = 0;
        ogles2_names_free(&sh->far_buf);
        while (sh->orphans) {
            struct OGLES2Buffer *b = sh->orphans;
            sh->orphans = b->next_orphan;
            free_buffer(ctx, b);
        }
    }
    if (!bs)
        return;
    FreeVec(bs);
    ctx->buf = 0;
}

/* ---- names and binding ---- */

/* Whether a member of ctx's share group uses b: its attribute arrays and
 * element binding, or one of its vertex array objects not bound. */
static BOOL in_use(struct OGLES2Context *ctx, const struct OGLES2Buffer *b)
{
    struct OGLES2Context *m;
    int a;
    for (m = ctx->share->first; m; m = m->share_next) {
        if (m->buf && m->buf->element == b)
            return TRUE;
        for (a = 0; a < OGLES2_MAX_VERTEX_ATTRIBS; a++)
            if (m->array[a].buffer == b)
                return TRUE;
        if (ogles2_vao_uses_buffer(m, b))
            return TRUE;
    }
    return FALSE;
}

/* A reference to b dropped: a deleted buffer nothing uses any more is freed. */
void ogles2_buffer_release(struct OGLES2Context *ctx, struct OGLES2Buffer *b)
{
    struct OGLES2Buffer **at;
    if (!b || !b->deleted || in_use(ctx, b))
        return;
    for (at = &ctx->share->orphans; *at; at = &(*at)->next_orphan)
        if (*at == b) {
            *at = b->next_orphan;
            break;
        }
    free_buffer(ctx, b);
}

static BOOL table_room(struct OGLES2BufState *bs, GLuint name)
{
    GLuint nn, j;
    struct OGLES2Buffer **tab;
    if (name < bs->sh->nbuf)
        return TRUE;
    nn = bs->sh->nbuf ? bs->sh->nbuf : 32;
    while (nn <= name)
        nn *= 2;
    if (!(tab = AllocVec(nn * sizeof(*tab), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    for (j = 0; j < bs->sh->nbuf; j++)
        tab[j] = bs->sh->buf[j];
    if (bs->sh->buf)
        FreeVec(bs->sh->buf);
    bs->sh->buf = tab;
    bs->sh->nbuf = nn;
    return TRUE;
}

static struct OGLES2Buffer *create(struct OGLES2BufState *bs, GLuint name)
{
    static ULONG uids;
    struct OGLES2Buffer *b;
    GLuint slot = ogles2_name_slot(&bs->sh->far_buf, name, TRUE);
    if (slot == OGLES2_NO_SLOT || !table_room(bs, slot) ||
        !(b = AllocVec(sizeof(*b), MEMF_ANY | MEMF_CLEAR))) {
        ogles2_name_forget(&bs->sh->far_buf, name);
        return 0;
    }
    b->name = name;
    Forbid(); /* other tasks' groups make buffers too */
    b->uid = ++uids;
    Permit();
    b->usage = b->usage_given = GL_STATIC_DRAW;
    bs->sh->buf[slot] = b;
    return b;
}

static struct OGLES2Buffer *by_name(struct OGLES2BufState *bs, GLuint name)
{
    GLuint slot = name ? ogles2_name_slot(&bs->sh->far_buf, name, FALSE) : OGLES2_NO_SLOT;
    return slot < bs->sh->nbuf ? bs->sh->buf[slot] : 0;
}

void ogles2_glGenBuffers(struct OGLES2Context *ctx, GLsizei n, GLuint *buffers)
{
    struct OGLES2BufState *bs;
    GLsizei k;
    GLuint i = 1;
    if (!ogles2_context_valid(ctx))
        return;
    if (n < 0) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!(bs = bs_get(ctx))) {
        ogles2_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    for (k = 0; k < n; k++) {
        while (i < bs->sh->nbuf && bs->sh->buf[i])
            i++;
        if (i >= OGLES2_NEAR_NAMES || !create(bs, i)) {
            ogles2_error(ctx, GL_OUT_OF_MEMORY);
            return;
        }
        if (buffers)
            buffers[k] = i;
    }
}

void ogles2_glDeleteBuffers(struct OGLES2Context *ctx, GLsizei n, const GLuint *buffers)
{
    if (ogles2_context_valid(ctx))
        ogles2_trace(ctx, "glDeleteBuffers", n, n > 0 && buffers ? buffers[0] : 0);
    struct OGLES2BufState *bs;
    struct OGLES2Context *m;
    GLsizei k;
    int a;
    if (!ogles2_context_valid(ctx))
        return;
    ogles2_labels_forget(ctx, GL_BUFFER_KHR, n, buffers); /* KHR_debug's labels of the names */
    if (n < 0) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!(bs = bs_get(ctx)) || !buffers)
        return;
    for (k = 0; k < n; k++) {
        struct OGLES2Buffer *b = by_name(bs, buffers[k]);
        if (!b)
            continue;
        /* GLES 2.0 2.9: a deleted buffer is unbound wherever it is bound
         * in the context, attribute arrays included; here in every member
         * of the share group (GL would keep it while bound elsewhere). Of
         * the vertex array objects only from the bound one: the others keep
         * it (below). */
        for (m = ctx->share->first; m; m = m->share_next) {
            struct OGLES2BufState *mbs = m->buf;
            if (mbs && mbs->array == b)
                mbs->array = 0;
            if (mbs && mbs->element == b)
                mbs->element = 0;
            for (a = 0; a < OGLES2_MAX_VERTEX_ATTRIBS; a++)
                if (m->array[a].buffer == b) {
                    m->array[a].buffer = 0;
                    m->array[a].pointer = 0;
                }
        }
        bs->sh->buf[ogles2_name_slot(&bs->sh->far_buf, b->name, FALSE)] = 0;
        ogles2_name_forget(&bs->sh->far_buf, b->name);
        if (in_use(ctx, b)) {
            b->deleted = TRUE;
            b->next_orphan = bs->sh->orphans;
            bs->sh->orphans = b;
        } else
            free_buffer(ctx, b);
    }
}

GLboolean ogles2_glIsBuffer(struct OGLES2Context *ctx, GLuint buffer)
{
    struct OGLES2BufState *bs;
    struct OGLES2Buffer *b;
    if (!ogles2_context_valid(ctx) || !(bs = bs_get(ctx)))
        return GL_FALSE;
    b = by_name(bs, buffer);
    return b && b->bound_once ? GL_TRUE : GL_FALSE;
}

void ogles2_glBindBuffer(struct OGLES2Context *ctx, GLenum target, GLuint buffer)
{
    struct OGLES2BufState *bs;
    struct OGLES2Buffer *b = 0;
    if (!ogles2_context_valid(ctx) || !(bs = bs_get(ctx)))
        return;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (buffer) {
        b = by_name(bs, buffer);
        /* GLES2 lets a program bind a name glGenBuffers did not return. */
        if (!b && !(b = create(bs, buffer))) {
            ogles2_error(ctx, GL_OUT_OF_MEMORY);
            return;
        }
        b->bound_once = TRUE;
    }
    if (target == GL_ARRAY_BUFFER)
        bs->array = b;
    else {
        struct OGLES2Buffer *old = bs->element;
        bs->element = b;
        if (old && old != b && old->deleted)
            ogles2_buffer_release(ctx, old); /* a vertex array object's deleted element buffer */
    }
}

static struct OGLES2Buffer *bound(struct OGLES2Context *ctx, struct OGLES2BufState *bs, GLenum target)
{
    if (target == GL_ARRAY_BUFFER)
        return bs->array;
    if (target == GL_ELEMENT_ARRAY_BUFFER)
        return bs->element;
    ogles2_error(ctx, GL_INVALID_ENUM);
    return 0;
}

static void buffer_data(struct OGLES2Context *ctx, GLenum target, GLsizeiptr size, const void *data,
                         GLenum usage)
{
    struct OGLES2BufState *bs;
    struct OGLES2Buffer *b;
    UBYTE *shadow = 0;
    if (!ogles2_context_valid(ctx) || !(bs = bs_get(ctx)))
        return;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (usage != GL_STREAM_DRAW && usage != GL_STATIC_DRAW && usage != GL_DYNAMIC_DRAW) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (size < 0) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!(b = bound(ctx, bs, target))) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (b->acting)
        act_end(ctx->share, b);
    b->usage_given = usage;
    /* The same size again (a program orphaning a buffer it streams through,
     * ioquake3's renderergl2 at every draw): the shadow is kept. Only the CPU
     * reads it (the GPU reads copies, and draws copy what they read), so
     * nothing waits; GL leaves the contents undefined without data. */
    if (size && b->data && (ULONG)size == b->size && !b->mapped) {
        if (data)
            memcpy(b->data, data, (ULONG)size);
        drop_copies(ctx, b);
        b->usage = usage;
        changed_all(b);
        return;
    }
    if (size && !(shadow = data ? AllocVec((ULONG)size, MEMF_ANY) : ogles2_alloc_clear((ULONG)size))) {
        ogles2_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    if (shadow && data)
        memcpy(shadow, data, (ULONG)size);
    drop_copies(ctx, b);
    if (b->data)
        FreeVec(b->data);
    b->data = shadow;
    b->size = (ULONG)size;
    b->usage = usage;
    b->mapped = FALSE; /* new storage: an old mapping is gone */
    free_blocks(b);
    changed_all(b);
}

/* Timed only with probe W or P (ogles2_upload_timed). */
void ogles2_glBufferData(struct OGLES2Context *ctx, GLenum target, GLsizeiptr size, const void *data,
                         GLenum usage)
{
    BOOL timed = ogles2_upload_timed(ctx);
    ULONG t0 = timed ? ogles2_clock_us() : 0;
    buffer_data(ctx, target, size, data, usage);
    if (timed && ogles2_context_valid(ctx))
        ctx->sum_bufdata += (double)(ULONG)(ogles2_clock_us() - t0);
}

/* Bytes [off, off+len) of the shadow changed (plan 7.5): each copy the open
 * job does not read re-converts the elements those bytes touch, in place;
 * a copy the open job reads is retired with it and rebuilt at its next use
 * (busy_change: not again and again). The data serial has been bumped already. */
static void patch_copies(struct OGLES2Context *ctx, struct OGLES2Buffer *b, ULONG off, ULONG len)
{
    ULONG busy = 0;
    int k;
    if (b->acting) {
        b->act_job = ctx->job_serial;
        return;
    }
    for (k = 0; k < OGLES2_BUFFER_COPIES; k++) {
        struct gpu_copy *c = &b->copy[k];
        ULONG stride, i0, i1, n;
        if (!c->mem.hostptr)
            continue;
        if (c->serial != b->serial - 1) {
            drop_copy(ctx, c);
            continue;
        }
        if (c->used_job && ogles2_job_uses(ctx, c->used_job)) {
            busy = c->used_job;
            drop_copy(ctx, c);
            continue;
        }
        c->serial = b->serial;
        if (c->type == GL_ELEMENT_ARRAY_BUFFER) { /* ogles2_buffer_index_copy's */
            i0 = off >> 1;
            i1 = (off + len + 1) >> 1;
            if (i1 > c->vertices)
                i1 = c->vertices;
            if (i0 < i1)
                ogles2_swap_indices16((UWORD *)c->mem.hostptr + i0, (const UWORD *)b->data + i0, i1 - i0, 0);
            continue;
        }
        stride = c->stride ? (ULONG)c->stride : c->elem_bytes;
        /* Element i spans [c->offset + i*stride, + elem_bytes). */
        if (off + len <= c->offset)
            continue;
        i0 = off + 1 > c->offset + c->elem_bytes ? (off + 1 - c->offset - c->elem_bytes + stride - 1) / stride : 0;
        i1 = (off + len - 1 - c->offset) / stride;
        if (i1 >= c->vertices)
            i1 = c->vertices - 1;
        if (i0 > i1)
            continue;
        n = i1 - i0 + 1;
        /* No cache call: the next flush cleans the whole data cache before
         * the GPU reads (job.c, clean_all). */
        c->convert((UBYTE *)c->mem.hostptr + i0 * c->dst_stride, c->dst_stride,
                   b->data + c->offset + i0 * stride, stride, n, c->size, c->type);
    }
    if (busy)
        busy_change(ctx, b, busy);
}

static void buffer_sub_data(struct OGLES2Context *ctx, GLenum target, GLintptr offset, GLsizeiptr size,
                            const void *data)
{
    struct OGLES2BufState *bs;
    struct OGLES2Buffer *b;
    if (!ogles2_context_valid(ctx) || !(bs = bs_get(ctx)))
        return;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!(b = bound(ctx, bs, target))) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (offset < 0 || size < 0 || (ULONG)offset + (ULONG)size > b->size) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!size || !data)
        return;
    memcpy(b->data + offset, data, (ULONG)size);
    changed(b, (ULONG)offset, (ULONG)size);
    patch_copies(ctx, b, (ULONG)offset, (ULONG)size);
}

/* Timed only with probe W or P (ogles2_upload_timed). */
void ogles2_glBufferSubData(struct OGLES2Context *ctx, GLenum target, GLintptr offset, GLsizeiptr size,
                            const void *data)
{
    BOOL timed = ogles2_upload_timed(ctx);
    ULONG t0 = timed ? ogles2_clock_us() : 0;
    buffer_sub_data(ctx, target, offset, size, data);
    if (timed && ogles2_context_valid(ctx))
        ctx->sum_bufdata += (double)(ULONG)(ogles2_clock_us() - t0);
}

void ogles2_glGetBufferParameteriv(struct OGLES2Context *ctx, GLenum target, GLenum pname,
                                   GLint *params)
{
    struct OGLES2BufState *bs;
    struct OGLES2Buffer *b;
    if (!ogles2_context_valid(ctx) || !params || !(bs = bs_get(ctx)))
        return;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!(b = bound(ctx, bs, target))) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (pname == GL_BUFFER_SIZE)
        *params = (GLint)b->size;
    else if (pname == GL_BUFFER_USAGE)
        *params = (GLint)b->usage_given;
    else if (pname == GL_BUFFER_ACCESS_OES)
        *params = GL_WRITE_ONLY_OES;
    else if (pname == GL_BUFFER_MAPPED_OES)
        *params = b->mapped ? GL_TRUE : GL_FALSE;
    else
        ogles2_error(ctx, GL_INVALID_ENUM);
}

/* AmigaOS 4's name for the same query (its OES_mapbuffer). */
void ogles2_glGetBufferParameterivOES(struct OGLES2Context *ctx, GLenum target, GLenum pname,
                                      GLint *params)
{
    ogles2_glGetBufferParameteriv(ctx, target, pname, params);
}

/* ---- OES_mapbuffer, EXT_map_buffer_range: the mapping is the shadow ---- */

void *ogles2_glMapBufferOES(struct OGLES2Context *ctx, GLenum target, GLenum access)
{
    struct OGLES2BufState *bs;
    struct OGLES2Buffer *b;
    if (!ogles2_context_valid(ctx) || !(bs = bs_get(ctx)))
        return 0;
    if ((target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) || access != GL_WRITE_ONLY_OES) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return 0;
    }
    if (!(b = bound(ctx, bs, target)) || b->mapped) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return 0;
    }
    b->mapped = TRUE;
    b->map_offset = 0;
    b->map_length = b->size;
    b->map_access = 0;
    return b->data;
}

/* EXT_map_buffer_range. The mapping is the shadow here too: a draw reads its
 * vertices and indices from the shadow when it is made or from copies made
 * earlier, so nothing waits for the GPU; what the program wrote goes into
 * the copies when it is unmapped, or flushed (GL_MAP_FLUSH_EXPLICIT_BIT_EXT).
 * Unsynchronized and invalidating mappings are the same. The checks are in
 * Mesa's order (bufferobj.c, validate_map_buffer_range). */
void *ogles2_glMapBufferRangeEXT(struct OGLES2Context *ctx, GLenum target, GLintptr offset, GLsizeiptr length,
                                 GLbitfield access)
{
    struct OGLES2BufState *bs;
    struct OGLES2Buffer *b;
    if (!ogles2_context_valid(ctx) || !(bs = bs_get(ctx)))
        return 0;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return 0;
    }
    if (!(b = bound(ctx, bs, target))) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return 0;
    }
    if (offset < 0 || length < 0 ||
        (access & ~(GLbitfield)(GL_MAP_READ_BIT_EXT | GL_MAP_WRITE_BIT_EXT | GL_MAP_INVALIDATE_RANGE_BIT_EXT |
                                GL_MAP_INVALIDATE_BUFFER_BIT_EXT | GL_MAP_FLUSH_EXPLICIT_BIT_EXT |
                                GL_MAP_UNSYNCHRONIZED_BIT_EXT))) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return 0;
    }
    if (!length || !(access & (GL_MAP_READ_BIT_EXT | GL_MAP_WRITE_BIT_EXT)) ||
        ((access & GL_MAP_READ_BIT_EXT) && (access & (GL_MAP_INVALIDATE_RANGE_BIT_EXT | GL_MAP_INVALIDATE_BUFFER_BIT_EXT |
                                                      GL_MAP_UNSYNCHRONIZED_BIT_EXT))) ||
        ((access & GL_MAP_FLUSH_EXPLICIT_BIT_EXT) && !(access & GL_MAP_WRITE_BIT_EXT))) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return 0;
    }
    if ((ULONG)offset + (ULONG)length > b->size) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return 0;
    }
    if (b->mapped) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return 0;
    }
    b->mapped = TRUE;
    b->map_offset = (ULONG)offset;
    b->map_length = (ULONG)length;
    b->map_access = access;
    return b->data + offset;
}

/* Bytes [offset, offset + length) of the mapping written. */
void ogles2_glFlushMappedBufferRangeEXT(struct OGLES2Context *ctx, GLenum target, GLintptr offset, GLsizeiptr length)
{
    struct OGLES2BufState *bs;
    struct OGLES2Buffer *b;
    if (!ogles2_context_valid(ctx) || !(bs = bs_get(ctx)))
        return;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!(b = bound(ctx, bs, target)) || !b->mapped || !(b->map_access & GL_MAP_FLUSH_EXPLICIT_BIT_EXT)) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (offset < 0 || length < 0 || (ULONG)offset + (ULONG)length > b->map_length) {
        ogles2_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!length)
        return;
    changed(b, b->map_offset + (ULONG)offset, (ULONG)length);
    patch_copies(ctx, b, b->map_offset + (ULONG)offset, (ULONG)length);
}

GLboolean ogles2_glUnmapBufferOES(struct OGLES2Context *ctx, GLenum target)
{
    struct OGLES2BufState *bs;
    struct OGLES2Buffer *b;
    if (!ogles2_context_valid(ctx) || !(bs = bs_get(ctx)))
        return GL_FALSE;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return GL_FALSE;
    }
    if (!(b = bound(ctx, bs, target)) || !b->mapped) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return GL_FALSE;
    }
    b->mapped = FALSE;
    if (b->map_access) { /* a range: what was written, unless flushed already */
        if ((b->map_access & GL_MAP_WRITE_BIT_EXT) && !(b->map_access & GL_MAP_FLUSH_EXPLICIT_BIT_EXT)) {
            changed(b, b->map_offset, b->map_length);
            patch_copies(ctx, b, b->map_offset, b->map_length);
        }
        return GL_TRUE;
    }
    /* Anything may have changed: every copy starts afresh. */
    if (b->acting) {
        b->act_job = ctx->job_serial;
    } else {
        ULONG busy = 0;
        int k;
        for (k = 0; k < OGLES2_BUFFER_COPIES; k++)
            if (b->copy[k].mem.hostptr && b->copy[k].used_job && ogles2_job_uses(ctx, b->copy[k].used_job))
                busy = b->copy[k].used_job;
        drop_copies(ctx, b);
        if (busy)
            busy_change(ctx, b, busy);
    }
    changed_all(b);
    return GL_TRUE;
}

void ogles2_glGetBufferPointervOES(struct OGLES2Context *ctx, GLenum target, GLenum pname, void **params)
{
    struct OGLES2BufState *bs;
    struct OGLES2Buffer *b;
    if (!ogles2_context_valid(ctx) || !params || !(bs = bs_get(ctx)))
        return;
    if ((target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) ||
        pname != GL_BUFFER_MAP_POINTER_OES) {
        ogles2_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!(b = bound(ctx, bs, target))) {
        ogles2_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    *params = b->mapped ? b->data + b->map_offset : 0;
}

/* ---- for the rest of the library ---- */

BOOL ogles2_buffer_query(struct OGLES2Context *ctx, GLenum pname, GLint *v)
{
    struct OGLES2BufState *bs = bs_get(ctx);
    if (pname == GL_ARRAY_BUFFER_BINDING) {
        *v = bs && bs->array ? (GLint)bs->array->name : 0;
        return TRUE;
    }
    if (pname == GL_ELEMENT_ARRAY_BUFFER_BINDING) {
        *v = bs && bs->element ? (GLint)bs->element->name : 0;
        return TRUE;
    }
    return FALSE;
}

/* The GL_ARRAY_BUFFER binding (glVertexAttribPointer captures it). */
struct OGLES2Buffer *ogles2_buffer_array(struct OGLES2Context *ctx)
{
    struct OGLES2BufState *bs = bs_get(ctx);
    return bs ? bs->array : 0;
}

GLuint ogles2_buffer_name(const struct OGLES2Buffer *b)
{
    return b ? b->name : 0;
}

ULONG ogles2_buffer_size(const struct OGLES2Buffer *b)
{
    return b ? b->size : 0;
}

/* glDrawElements' indices in the GL_ELEMENT_ARRAY_BUFFER: `offset` bytes
 * into it, `bytes` long; NULL without an element buffer (the indices are
 * then the application's pointer) or with the range outside it (*bad). */
const void *ogles2_buffer_indices(struct OGLES2Context *ctx, ULONG offset, ULONG bytes, BOOL *bad)
{
    struct OGLES2BufState *bs = bs_get(ctx);
    *bad = FALSE;
    if (!bs || !bs->element)
        return 0;
    if (!bs->element->data || offset + bytes > bs->element->size || offset + bytes < offset) {
        *bad = TRUE;
        return 0;
    }
    return bs->element->data + offset;
}

/* The GL_ELEMENT_ARRAY_BUFFER binding, 0 without one. */
struct OGLES2Buffer *ogles2_buffer_element(struct OGLES2Context *ctx)
{
    struct OGLES2BufState *bs = bs_get(ctx);
    return bs ? bs->element : 0;
}

void ogles2_buffer_set_element(struct OGLES2Context *ctx, struct OGLES2Buffer *b)
{
    struct OGLES2BufState *bs = bs_get(ctx);
    if (bs)
        bs->element = b;
}

/* The copy ogles2_buffer_index_copy made of b as it is; 0: none. */
static struct gpu_copy *index_copy_held(struct OGLES2Buffer *b)
{
    int k;
    for (k = 0; k < OGLES2_BUFFER_COPIES; k++)
        if (b->copy[k].serial == b->serial && b->copy[k].mem.hostptr && b->copy[k].type == GL_ELEMENT_ARRAY_BUFFER)
            return &b->copy[k];
    return 0;
}

/* A place for a new copy of b: an empty one, else the first's. */
static struct gpu_copy *copy_place(struct OGLES2Context *ctx, struct OGLES2Buffer *b)
{
    int k;
    for (k = 0; k < OGLES2_BUFFER_COPIES; k++)
        if (!b->copy[k].mem.hostptr)
            return &b->copy[k];
    drop_copy(ctx, &b->copy[0]);
    return &b->copy[0];
}

/* A GL_STATIC_DRAW element buffer read as 16-bit indices: a GPU copy of the
 * whole of it, little-endian, kept as one of its copies (the marker type
 * GL_ELEMENT_ARRAY_BUFFER, which no attribute has), so that VC4 can point an
 * indexed draw at it instead of converting the indices at every draw
 * (draw_vc4.c; 2 ms a frame of 80,000 indices on a Pi 3). It has no convert
 * function: glBufferSubData swaps what it changes (patch_copies). Returns
 * its GPU address, 0 without one (another usage, an odd size, no memory). */
ULONG ogles2_buffer_index_copy(struct OGLES2Context *ctx, struct OGLES2Buffer *b)
{
    struct gpu_copy *c;
    if (!b || b->usage != GL_STATIC_DRAW || !b->data || b->size < 2 || b->mapped)
        return 0;
    if ((c = index_copy_held(b)) != 0) {
        c->used_job = ctx->job_serial;
        return (ULONG)c->mem.hostptr;
    }
    c = copy_place(ctx, b);
    if (ogles2_mem_alloc_dirty(&c->mem, (b->size & ~1UL) + 4) < 0) { /* written whole below */
        memset(c, 0, sizeof(*c));
        return 0;
    }
    ctx->n_buf_made++;
    /* No cache call: the job that reads it is flushed after a clean of the
     * whole data cache (job.c, clean_all). */
    ogles2_swap_indices16((UWORD *)c->mem.hostptr, (const UWORD *)b->data, b->size >> 1, 0);
    c->serial = b->serial;
    c->type = GL_ELEMENT_ARRAY_BUFFER;
    c->elem_bytes = 2;
    c->vertices = b->size >> 1;
    c->used_job = ctx->job_serial;
    return (ULONG)c->mem.hostptr;
}

/* A buffer the application changes as it draws (GL_DYNAMIC_DRAW or
 * GL_STREAM_DRAW): its shadow, which a draw converts the vertices it reads
 * from into the job's state buffer, as from a client array. NULL for a
 * GL_STATIC_DRAW buffer: draws read its kept GPU copies (ogles2_buffer_copy),
 * which would be made again, whole, after every change. */
const UBYTE *ogles2_buffer_stream(const struct OGLES2Buffer *b)
{
    return b->usage != GL_STATIC_DRAW ? b->data : 0;
}

/* Its shadow whatever its usage: for a backend that must read vertices on the
 * CPU (VC4: indices spanning more than its 16 bits, draw_vc4.c). */
const UBYTE *ogles2_buffer_shadow(const struct OGLES2Buffer *b)
{
    return b->data;
}

/* Copy c holds b's data as they are, read so. */
static inline BOOL copy_holds(const struct OGLES2Buffer *b, const struct gpu_copy *c, ULONG phase, GLint size,
                              GLenum type, GLsizei stride)
{
    return c->serial == b->serial && c->mem.hostptr && c->offset == phase && c->size == size && c->type == type &&
           c->stride == stride;
}

typedef void convert_fn(UBYTE *dst, ULONG dst_stride, const UBYTE *src, ULONG src_stride, ULONG count, GLint size,
                        GLenum type);

/* Copy c, an empty one, of b's data as an array of `size` components of
 * `type` has them, elements from `phase` on `stride` (0: packed) apart: its
 * memory and what it holds; the elements are still to be converted
 * (convert_copies). FALSE: no memory. */
static BOOL copy_begin(struct OGLES2Context *ctx, struct OGLES2Buffer *b, struct gpu_copy *c, ULONG phase, GLint size,
                       GLenum type, GLsizei stride, ULONG elem_bytes, convert_fn *convert)
{
    ULONG n = (b->size - phase - elem_bytes) / (stride ? (ULONG)stride : elem_bytes) + 1;
    c->dst_stride = (elem_bytes + 3) & ~3UL;
    if (ogles2_mem_alloc_dirty(&c->mem, c->dst_stride * n) < 0) { /* written whole by convert_copies */
        memset(c, 0, sizeof(*c));
        return FALSE;
    }
    c->serial = b->serial;
    c->elem_bytes = elem_bytes;
    c->convert = convert;
    c->offset = phase;
    c->size = size;
    c->type = type;
    c->stride = stride;
    c->vertices = n;
    c->used_job = ctx->job_serial;
    ctx->n_buf_made++;
    return TRUE;
}

/* The elements of m new copies of b, in strips of its data: a pass over a
 * large buffer for each array read all of it from memory each time (ogles3,
 * 3 MB of position, normal, texture coordinate and colour: 41 ns a vertex, in
 * strips 21; 2026-12-26). The job that reads them is flushed after a clean of
 * the whole data cache (job.c, clean_all): no cache call here. */
#define COPY_STRIP (128UL << 10) /* it and what is made of it within the Pi 4's 1 MB second cache (the Pi 3's: 512 KB) */
static void convert_copies(const struct OGLES2Buffer *b, struct gpu_copy *const *list, int m)
{
    ULONG done[OGLES2_BUFFER_COPIES], strip = m > 1 ? COPY_STRIP : b->size, end = 0;
    int k;
    memset(done, 0, sizeof(done));
    do {
        end = b->size - end > strip ? end + strip : b->size;
        for (k = 0; k < m; k++) {
            const struct gpu_copy *c = list[k];
            ULONG st = c->stride ? (ULONG)c->stride : c->elem_bytes, i = done[k], to = c->vertices;
            if (end < b->size) { /* the elements that begin before the strip's end */
                ULONG n = end > c->offset ? (end - c->offset + st - 1) / st : 0;
                if (n < to)
                    to = n;
            }
            if (i < to)
                c->convert((UBYTE *)c->mem.hostptr + i * c->dst_stride, c->dst_stride, b->data + c->offset + i * st, st,
                           to - i, c->size, c->type);
            done[k] = to;
        }
    } while (end < b->size);
}

/* Copies of b, a large buffer, for the arrays `mask` (a bit each) that read
 * it and have none, all made in one go (convert_copies). Only empty places
 * are taken; what is left out (no place, no memory) is made alone when it is
 * asked for. With `ahead` no draw is reading them yet (ogles2_buffer_prepare). */
static void copies_together(struct OGLES2Context *ctx, struct OGLES2Buffer *b, ULONG mask, convert_fn *convert,
                            BOOL ahead)
{
    struct gpu_copy *list[OGLES2_BUFFER_COPIES], *c;
    int i, k, m = 0;
    for (i = 0; i < OGLES2_MAX_VERTEX_ATTRIBS; i++) {
        const struct OGLES2Array *a = &ctx->array[i];
        ULONG es = (ULONG)(type_size(a->type) * a->size), off = (ULONG)a->pointer, phase;
        if (!(mask & (1UL << i)) || !a->enabled || a->buffer != b || es > b->size || off > b->size - es)
            continue;
        phase = off % (a->stride ? (ULONG)a->stride : es);
        for (c = 0, k = 0; k < OGLES2_BUFFER_COPIES; k++) {
            if (copy_holds(b, &b->copy[k], phase, a->size, a->type, a->stride))
                break;
            if (!c && !b->copy[k].mem.hostptr)
                c = &b->copy[k];
        }
        if (k == OGLES2_BUFFER_COPIES && c && copy_begin(ctx, b, c, phase, a->size, a->type, a->stride, es, convert)) {
            if (ahead)
                c->used_job = 0;
            list[m++] = c;
        }
    }
    if (m)
        convert_copies(b, list, m);
}

/* A GPU copy of buffer `b` read as an attribute array of `size` components
 * of `type` at `offset` with `stride` (0: packed): converted with
 * `convert` (the backend's, as for client arrays) into tightly packed
 * elements; a large buffer's with those of the draw's other arrays.
 * Returns its GPU address of vertex 0 and its stride; 0 if out of memory or
 * the buffer holds no complete element at `offset`. *vertices: how many. */
ULONG ogles2_buffer_copy(struct OGLES2Context *ctx, struct OGLES2Buffer *b, ULONG offset, GLint size,
                         GLenum type, GLsizei stride, ULONG elem_bytes, ULONG *dst_stride, ULONG *vertices,
                         void (*convert)(UBYTE *dst, ULONG dst_stride, const UBYTE *src,
                                         ULONG src_stride, ULONG count, GLint size, GLenum type))
{
    struct gpu_copy *c;
    ULONG src_stride = stride ? (ULONG)stride : elem_bytes;
    /* A copy holds every element of the buffer at the same place within a
     * vertex (offset modulo stride), from the first: arrays that differ only
     * by whole vertices share it (ioquake3's renderergl2 keeps all of a
     * model's animation frames in one buffer and moves the offset a frame
     * at a time). The array's vertex 0 is element `skip` of the copy. */
    ULONG phase = offset % src_stride, skip = offset / src_stride;
    BOOL again = FALSE;
    int k;
search:
    for (k = 0; k < OGLES2_BUFFER_COPIES; k++) {
        c = &b->copy[k];
        if (copy_holds(b, c, phase, size, type, stride)) {
            if (skip >= c->vertices)
                return 0;
            c->used_job = ctx->job_serial;
            *dst_stride = c->dst_stride;
            *vertices = c->vertices - skip;
            return (ULONG)c->mem.hostptr + skip * c->dst_stride;
        }
    }
    if (!b->data || offset + elem_bytes > b->size)
        return 0;
    if (b->size > COPY_STRIP && !again) { /* the draw's other arrays in this buffer with it */
        const struct OGLES2Program *p = ctx->program;
        ULONG mask = 0;
        for (k = 0; p && p->nslots != 0xff && k < p->nslots; k++)
            if (p->slot_attrib[k] < OGLES2_MAX_VERTEX_ATTRIBS)
                mask |= 1UL << p->slot_attrib[k];
        if (mask & (mask - 1)) {
            copies_together(ctx, b, mask, convert, FALSE);
            again = TRUE;
            goto search;
        }
    }
    c = copy_place(ctx, b);
    if (!copy_begin(ctx, b, c, phase, size, type, stride, elem_bytes, convert))
        return 0;
    convert_copies(b, &c, 1);
    *dst_stride = c->dst_stride;
    *vertices = c->vertices - skip;
    return (ULONG)c->mem.hostptr + skip * c->dst_stride;
}

/* The copy an array's first draw would make (ogles2_buffer_copy's arguments),
 * made now, with those of the other enabled arrays in a large buffer. FALSE:
 * no memory. One that is there keeps its used_job (marked with the serial of
 * a job not begun, it would look unused while an earlier job still reads it,
 * and glBufferSubData would write into it); a new one is no job's yet, and is
 * changed in place until it is drawn. */
BOOL ogles2_buffer_prepare(struct OGLES2Context *ctx, struct OGLES2Buffer *b, ULONG offset, GLint size, GLenum type,
                           GLsizei stride, ULONG elem_bytes)
{
    ULONG phase = offset % (stride ? (ULONG)stride : elem_bytes), made = ctx->n_buf_made;
    struct gpu_copy *c;
    int k, pass;
    if (!b->data || b->mapped || elem_bytes > b->size || offset > b->size - elem_bytes)
        return TRUE; /* nothing to make */
    for (pass = 0; pass < 2; pass++) {
        for (k = 0; k < OGLES2_BUFFER_COPIES; k++)
            if (copy_holds(b, &b->copy[k], phase, size, type, stride)) {
                ctx->n_buf_prepared += ctx->n_buf_made - made;
                return TRUE;
            }
        if (b->size <= COPY_STRIP)
            break;
        if (!pass)
            copies_together(ctx, b, ~0UL, ogles2_backend->convert, TRUE);
    }
    c = copy_place(ctx, b);
    if (!copy_begin(ctx, b, c, phase, size, type, stride, elem_bytes, ogles2_backend->convert))
        return FALSE;
    c->used_job = 0;
    convert_copies(b, &c, 1);
    ctx->n_buf_prepared += ctx->n_buf_made - made;
    return TRUE;
}

/* The same for the element buffer, read as 16-bit indices (ogles2_buffer_index_copy). */
BOOL ogles2_buffer_prepare_index(struct OGLES2Context *ctx)
{
    struct OGLES2Buffer *b = ogles2_buffer_element(ctx);
    if (!b || b->usage != GL_STATIC_DRAW || !b->data || b->size < 2 || b->mapped || index_copy_held(b))
        return TRUE;
    if (!ogles2_buffer_index_copy(ctx, b))
        return FALSE;
    index_copy_held(b)->used_job = 0;
    ctx->n_buf_prepared++;
    return TRUE;
}
