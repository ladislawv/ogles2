/*
 * vc4uniforms: the Pi 3's uniform streams by themselves, on any machine: the
 * library's ogles2/vc4/draw_vc4.c (built into this program, without a GPU)
 * against the code it had until 2026-12-28 (a word at a time through a switch):
 * recipes at random with every type, more words asked for than there are, the
 * built-in image's (no lists); then a program's coordinate and vertex streams
 * over random changes (a uniform, the viewport, the depth range, the flip, the
 * job, the variant, the context), reused or not. Then the times of a draw's
 * three streams. Needs no GL and opens no library. Nothing to see. Package
 * m10-2.   usage: vc4uniforms
 * Lines: PASS / FAIL, then  UNIF <what> <ns>
 */
#include <stdio.h>
#include <stdlib.h>
#include <devices/timer.h>
#include <proto/timer.h>
#include "../../ogles2/vc4/draw_vc4.c"

struct Device *TimerBase;
static struct timerequest tr;

/* ---- what draw_vc4.c takes from the library ---- */

ULONG ogles2_job_gen = 1;
static ULONG mem[2][4096], used, half; /* each stream from its half's start, or after the last */
uint8_t *vc4_buf_alloc(struct vc4_buf *b, uint32_t size, uint32_t align, uint32_t *bus)
{
    UBYTE *p;
    if (used + size > sizeof(mem[0]))
        used = 0;
    p = (UBYTE *)mem[half] + used;
    used += size;
    *bus = 0xc0000000UL + (ULONG)p;
    return p;
}
void ogles2_log(const char *fmt, ...) {}
void never(void)
{
    printf("FAIL: a function that needs the library was called\n");
    exit(20);
}
#define NEVER(name) __asm__(".text\n\t.even\n\t.globl _" #name "\n_" #name ":\n\tjmp _never\n");
NEVER(ogles2_buffer_copy)
NEVER(ogles2_buffer_index_copy)
NEVER(ogles2_buffer_shadow)
NEVER(ogles2_buffer_stream)
NEVER(ogles2_clock_us)
NEVER(ogles2_image_keyed)
NEVER(ogles2_job_begin)
NEVER(ogles2_job_flush)
NEVER(ogles2_vc4_bus)
NEVER(ogles2_vc4_draw_keys)
NEVER(ogles2_vc4_sampler)
NEVER(ogles2_vc4_stencil_words)
NEVER(vc4_cl_room)

/* ---- the code before ---- */

static __attribute__((noinline)) ULONG old_uniforms(struct OGLES2Context *ctx, struct vc4_ctx *c, const struct draw_info *di,
                            const struct OGLES2Variant *v)
{
    int si = v->stage == OGLES2_VARIANT_FS ? 1 : 0;
    const struct OGLES2State *s = &ctx->state;
    const ULONG *cb = di->p->cbuf[si];
    UWORD ncb = di->p->image->cbuf_words[si];
    ULONG bus, k;
    UBYTE *u = claim(c, (v->nrecipe + 1) * 4UL, 4, &bus);
    if (!u)
        return 0;
    ctx->n_uwords += v->nrecipe;
    for (k = 0; k < v->nrecipe; k++) {
        ULONG d = v->rdata[k], w, x = d & (OGLES2_MAX_STAGE_SAMPLERS - 1);
        switch (v->rtype[k]) {
        case VC4_U_CONSTANT: w = d; break;
        case VC4_U_UNIFORM: w = d < ncb ? cb[d] : 0; break;
        case VC4_U_VIEWPORT_X_SCALE: w = fbits(di->vp_xs); break;
        case VC4_U_VIEWPORT_Y_SCALE: w = fbits(di->vp_ys); break;
        case VC4_U_VIEWPORT_Z_OFFSET: w = fbits(di->vp_zo); break;
        case VC4_U_VIEWPORT_Z_SCALE: w = fbits(di->vp_zs); break;
        case VC4_U_TEXTURE_CONFIG_P0: { /* patch 0018: a plane in bits 16 and up; 0022: 4 to 7 the negatives' */
            const ULONG *tp = di->sm->p[si][x];
            ULONG pl = (d >> 16) & 7;
            w = pl < 4 ? tp[0] + pl * tp[3] : tp[4] + (pl - 4) * tp[3];
            break;
        }
        case VC4_U_TEXTURE_CONFIG_P1: w = di->sm->p[si][x][1]; break;
        case VC4_U_TEXTURE_CONFIG_P2: /* BSLOD: an explicit LOD (Mesa's: the recipe's bit 16) */
            w = di->sm->p[si][x][2] | ((d >> 16) & 1);
            break;
        case VC4_U_TEXTURE_FIRST_LEVEL: w = fbits((GLfloat)di->sm->first[si][x]); break;
        case VC4_U_UBO0_ADDR: /* the array's offset in the buffer (Mesa's reloc: + data) */
            w = di->ubo[si] + d;
            break;
        case VC4_U_BLEND_CONST_COLOR_X:
        case VC4_U_BLEND_CONST_COLOR_Y:
        case VC4_U_BLEND_CONST_COLOR_Z:
        case VC4_U_BLEND_CONST_COLOR_W:
            w = fbits(s->blend_color[v->rtype[k] - VC4_U_BLEND_CONST_COLOR_X]);
            break;
        case VC4_U_BLEND_CONST_COLOR_RGBA: { /* in the target's byte order (Mesa: its format swizzle) */
            ULONG b[4], j;
            for (j = 0; j < 4; j++)
                b[j] = (ULONG)(s->blend_color[j] * 255.0f + 0.5f);
            w = di->color_format == 1 ? b[2] | b[1] << 8 | b[0] << 16 | b[3] << 24
              : di->color_format == 2 ? b[0] | b[1] << 8 | b[2] << 16
                                      : b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24;
            break;
        }
        case VC4_U_BLEND_CONST_COLOR_AAAA:
            w = 0x01010101UL * (ULONG)(s->blend_color[3] * 255.0f + 0.5f);
            break;
        case VC4_U_STENCIL: w = d < 3 ? di->stencil[d] : 0; break;
        case VC4_U_SAMPLE_MASK: {
            ULONG m = 0xf;
            if (ctx->job_msaa && (s->caps & OGLES2_CAP_SAMPLE_COVERAGE)) {
                int n = (int)(s->sample_coverage_value * 4.0f + 0.5f);
                m = (1UL << n) - 1;
                if (s->sample_coverage_invert)
                    m = ~m & 0xf;
            }
            w = m;
            break;
        }
        case VC4_U_UNIFORMS_ADDRESS: w = bus; break;
        case VC4_U_TEXRECT_SCALE_X: w = fbits(1.0f / di->sm->emu[si][x][3]); break;
        case VC4_U_TEXRECT_SCALE_Y: w = fbits(1.0f / di->sm->emu[si][x][4]); break;
        case VC4_U_TEXTURE_LOD_BIAS:
        case VC4_U_TEXTURE_MIN_LOD:
        case VC4_U_TEXTURE_MAX_LOD:
        case VC4_U_TEXTURE_WIDTH:
        case VC4_U_TEXTURE_HEIGHT:
            w = fbits(di->sm->emu[si][x][v->rtype[k] - VC4_U_TEXTURE_LOD_BIAS]);
            break;
        default: w = 0; break; /* MSAA textures, UBO 1, border colour: not in GLES2 */
        }
        vc4_put32(u + 4 * k, w);
    }
    vc4_put32(u + 4 * k, 0);
    return bus;
}

/* ---- random recipes and state ---- */

static ULONG seed = 0x1d872b41;
static ULONG rnd(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}
static GLfloat rndf(void) { return (GLfloat)(LONG)(rnd() & 0xffff) / 65536.0f; }

static struct OGLES2Context ctxs[2];
static struct vc4_ctx vc;
static struct OGLES2Program prog;
static struct OGLES2Image image;
static struct samplers sm;
static struct draw_info di;
#define WORDS 300
#define ENTRIES 100
static ULONG cbuf[2][WORDS + 1], cbuf_le[2][WORDS + 1];
struct recipe
{
    ULONG type[ENTRIES], data[ENTRIES];
    UWORD idx[ENTRIES], special[ENTRIES];
};
static struct recipe recipes[6];
static struct OGLES2Variant vars[6];

static void set_word(int st, ULONG at, ULONG w) /* program.c's ogles2_cbuf_set */
{
    cbuf[st][at] = w;
    cbuf_le[st][at] = vc4_le32(w);
    prog.cbuf_ver[st]++;
}

/* A variant as the loader makes it (v3dp.c); most of it uniforms */
static void variant(int k, int stage, ULONG n, ULONG others)
{
    struct recipe *r = &recipes[k];
    struct OGLES2Variant *v = &vars[k];
    ULONG j, bad;
    BOOL z;
    memset(v, 0, sizeof(*v));
    v->stage = (UBYTE)stage;
    v->nrecipe = (UWORD)n;
    v->rtype = r->type;
    v->rdata = r->data;
    for (j = 0; j < n; j++) {
        r->type[j] = rnd() % 100 >= others ? VC4_U_UNIFORM
                   : stage == OGLES2_VARIANT_FS ? rnd() % 30 : rnd() % 8 ? rnd() % 6 : rnd() % 30;
        r->data[j] = r->type[j] == VC4_U_UNIFORM ? rnd() % (rnd() % 200 ? image.cbuf_words[stage == OGLES2_VARIANT_FS] + !image.cbuf_words[stage == OGLES2_VARIANT_FS] : 70000)
                   : r->type[j] >= VC4_U_TEXTURE_CONFIG_P0 && r->type[j] <= VC4_U_TEXTURE_CONFIG_P2 ? rnd() & 0x7000f : rnd() & 0xff;
    }
    ogles2_vc4_variant_recipe(v, &z, &bad);
    if (rnd() % 10) {
        for (j = 0; j < n; j++) {
            r->idx[j] = 0;
            if (r->type[j] == VC4_U_UNIFORM && r->data[j] < 65536)
                r->idx[j] = (UWORD)r->data[j];
            else
                r->special[v->nspecial++] = (UWORD)j;
        }
        v->uidx = r->idx;
        v->special = r->special;
    } else {
        v->no_textures = 0; /* as the built-in image's */
    }
}

/* ogles2_vc4_draw's part of it */
static void draw_state_now(struct OGLES2Context *ctx)
{
    const struct OGLES2State *s = &ctx->state;
    uniform_state(ctx);
    di.p = &prog;
    di.sm = &sm;
    di.vp_xs = (float)ctx->viewport[2] * 0.5f * 16.0f;
    di.vp_ys = (float)ctx->viewport[3] * (y_down(ctx) ? -0.5f : 0.5f) * 16.0f;
    di.vp_zs = (s->depth_range[1] - s->depth_range[0]) * 0.5f;
    di.vp_zo = (s->depth_range[1] + s->depth_range[0]) * 0.5f;
}

static ULONG checks, wrong, reused;
static void same(const char *what, ULONG bus, const struct OGLES2Variant *v, struct OGLES2Context *ctx)
{
    const ULONG *u = (const ULONG *)(bus - 0xc0000000UL), *o;
    ULONG obus, k;
    half = 1;
    used = 0;
    obus = old_uniforms(ctx, &vc, &di, v);
    half = 0;
    o = (const ULONG *)(obus - 0xc0000000UL);
    checks++;
    for (k = 0; k <= v->nrecipe; k++) {
        ULONG w = k < v->nrecipe && v->rtype[k] == VC4_U_UNIFORMS_ADDRESS ? vc4_le32(bus) : o[k];
        if (u[k] != w) {
            if (wrong++ < 30)
                printf("%s: stage %d, word %lu of %d (type %lu): %08lx, not %08lx\n", what, v->stage, (unsigned long)k,
                       v->nrecipe, (unsigned long)v->rtype[k], (unsigned long)u[k], (unsigned long)w);
            break;
        }
    }
}

static ULONG now(ULONG *hz)
{
    struct EClockVal e;
    *hz = ReadEClock(&e);
    return e.ev_lo;
}
#define TIME(name, code) \
    do { \
        ULONG hz, t0 = now(&hz), t, reps = 0, r; \
        do { \
            for (r = 0; r < 500; r++) { \
                code; \
            } \
            reps += 500; \
            t = now(&hz) - t0; \
        } while (t < hz / 5); \
        printf("UNIF %-44s %6lu ns\n", name, (unsigned long)((unsigned long long)t * 1000000000 / hz / reps)); \
    } while (0)

int main(void)
{
    static const UBYTE stages[3] = {OGLES2_VARIANT_CS, OGLES2_VARIANT_VS, OGLES2_VARIANT_FS};
    ULONG i, j, *u, *w;
    if (OpenDevice((STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest *)&tr, 0))
        return 20;
    TimerBase = tr.tr_node.io_Device;
    prog.image = &image;
    for (i = 0; i < 2; i++) {
        prog.cbuf[i] = cbuf[i];
        prog.cbuf_le[i] = cbuf_le[i];
        for (j = 0; j < 4; j++)
            ctxs[i].state.blend_color[j] = rndf();
        ctxs[i].viewport[2] = 640;
        ctxs[i].viewport[3] = 480;
        ctxs[i].state.depth_range[1] = 1.0f;
    }
    for (w = (ULONG *)&sm; w < (ULONG *)(&sm + 1); w++)
        *w = rnd();
    for (i = 0; i < sizeof(sm.emu) / 4; i++)
        ((GLfloat *)sm.emu)[i] = 1.0f + rndf() * 100.0f;
    /* streams of random recipes */
    for (i = 0; i < 20000; i++) {
        struct OGLES2Context *ctx = &ctxs[0];
        int st = (int)(rnd() % 3);
        if (!(i % 50))
            for (j = 0; j < 2; j++) {
                ULONG k;
                image.cbuf_words[j] = (UWORD)(rnd() % (WORDS + 1));
                for (k = 0; k < image.cbuf_words[j]; k++)
                    set_word((int)j, k, rnd());
            }
        for (j = 0; j < 3; j++)
            di.stencil[j] = rnd();
        di.ubo[0] = rnd();
        di.ubo[1] = rnd();
        di.color_format = (UBYTE)(rnd() % 4);
        ctx->job_msaa = rnd() & 1;
        ctx->state.caps = rnd() & 1 ? OGLES2_CAP_SAMPLE_COVERAGE : 0;
        ctx->state.sample_coverage_value = rndf();
        ctx->state.sample_coverage_invert = rnd() & 1;
        ctx->probe = rnd() % 8 ? 0 : OGLES2_PROBE_WHOLE_STREAMS;
        draw_state_now(ctx);
        variant(0, stages[st], rnd() % (ENTRIES + 1), rnd() % 101);
        used = 0;
        same("a stream", write_uniforms(ctx, &vc, &di, &vars[0], &u), &vars[0], ctx);
    }
    /* a program's vertex streams over changes */
    ctxs[0].probe = 0;
    for (i = 0; i < 40000; i++) {
        struct OGLES2Context *ctx;
        static ULONG which, cx;
        ULONG k = i & 1, before;
        const struct OGLES2Variant *v;
        if (!(i % 400)) {
            for (j = 0; j < 2; j++)
                image.cbuf_words[j] = (UWORD)(1 + rnd() % WORDS);
            for (j = 0; j < 6; j++)
                variant((int)j, stages[j % 3], 1 + rnd() % 20, 30);
            for (j = 0; j < 2; j++) { /* no TMU words in one pair, as most vertex shaders */
                ULONG e;
                for (e = 0; e < vars[j].nrecipe; e++)
                    if (recipes[j].type[e] > VC4_U_VIEWPORT_Z_SCALE)
                        recipes[j].type[e] = VC4_U_VIEWPORT_X_SCALE + e % 4;
                vars[j].no_textures = vars[j].uidx != 0;
                vars[j].uses_ubo = 0;
            }
            ogles2_job_gen++;
        }
        if (!(rnd() % 3)) { /* a change (a new job empties the memory) */
            ctx = &ctxs[cx];
            switch (rnd() % 9) {
            case 0: case 1: set_word(0, rnd() % image.cbuf_words[0], rnd()); break;
            case 2: ctx->viewport[2] = (GLint)(rnd() & 1023); break;
            case 3: ctx->viewport[3] = (GLint)(rnd() & 1023); break;
            case 4: ctx->state.depth_range[rnd() & 1] = rndf(); break;
            case 5: ctx->fb_flip ^= 1; break;
            case 6: ctx->state.clip_origin = rnd() & 1 ? GL_UPPER_LEFT_EXT : GL_LOWER_LEFT_EXT; break;
            case 7: ogles2_job_gen++; break;
            default: if (rnd() & 1) which = 3 - which; else cx ^= 1; break;
            }
        }
        if (used > sizeof(mem[0]) / 2) { /* memory of an earlier job written over: a new one */
            used = 0;
            memset(mem[0], 0x5a, sizeof(mem[0]));
            ogles2_job_gen++;
        }
        ctx = &ctxs[cx];
        v = &vars[which + k];
        draw_state_now(ctx);
        before = used;
        {
            ULONG bus = vertex_uniforms(ctx, &vc, &di, (int)k, v), at = used;
            if (used == before)
                reused++;
            same("a vertex stream", bus, v, ctx);
            used = at;
        }
    }
    printf("%s: the Pi 3's uniform streams, %lu checks, %lu wrong, %lu reused\n", wrong || reused < 5000 ? "FAIL" : "PASS",
           (unsigned long)checks, (unsigned long)wrong, (unsigned long)reused);
    /* a draw's streams: 24, 24 and 16 words, a sixth of them not uniforms */
    image.cbuf_words[0] = image.cbuf_words[1] = 64;
    for (j = 0; j < 3; j++) {
        do
            variant((int)j, stages[j], j == 2 ? 16 : 24, 17);
        while (!vars[j].uidx || VC4_PROG_C(&vars[j])->cbuf_need > 64 || (j < 2 && !vars[j].no_textures));
    }
    draw_state_now(&ctxs[0]);
    TIME("a draw's three streams, before", (used = 0, old_uniforms(&ctxs[0], &vc, &di, &vars[0]),
                                            old_uniforms(&ctxs[0], &vc, &di, &vars[1]),
                                            old_uniforms(&ctxs[0], &vc, &di, &vars[2])));
    TIME("now, a vertex uniform changed", (used = 0, prog.cbuf_ver[0]++, uniform_state(&ctxs[0]),
                                           vertex_uniforms(&ctxs[0], &vc, &di, 0, &vars[0]),
                                           vertex_uniforms(&ctxs[0], &vc, &di, 1, &vars[1]),
                                           write_uniforms(&ctxs[0], &vc, &di, &vars[2], &u)));
    TIME("now, no vertex uniform changed", (used = 1024, uniform_state(&ctxs[0]),
                                            vertex_uniforms(&ctxs[0], &vc, &di, 0, &vars[0]),
                                            vertex_uniforms(&ctxs[0], &vc, &di, 1, &vars[1]),
                                            write_uniforms(&ctxs[0], &vc, &di, &vars[2], &u)));
    CloseDevice((struct IORequest *)&tr);
    return wrong ? 5 : 0;
}
