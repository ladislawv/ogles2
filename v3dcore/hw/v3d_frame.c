/*
 * (C) 2025-2026 Dennis van der Boon
 */

#include "../include/v3d_frame.h"
#include "v3d_hw.h"
#include "v3d_debug.h"

#include <exec/execbase.h>
#include <proto/exec.h>

static ULONG divRoundUp(ULONG a, ULONG b)
{
    return (a + b - 1) / b;
}

/* Default D32F. Set only by mglChooseZBufferDepth and read only by
 * v3d_context_init, so a new value takes effect at the next context
 * creation -- see the declaration in v3d_frame.h for why it must be a
 * pre-context global and why it is named Z-BUFFER depth, not screen depth. */
int g_v3d_requested_zbuffer_bits = 32;

int g_v3d_requested_msaa = 0;

/* ogles2: the control-list generation is the front end's (ogles2_job_gen,
 * ogles2/job.c, PI3_PLAN §5.1 step 2). */

void v3d_frame_compute_pool_sizes(v3d_u16 width, v3d_u16 height,
                                   int zbuffer_bits, int msaa,
                                   v3d_u32* zbuffer_size,
                                   v3d_u32* tile_state_size,
                                   v3d_u32* tile_alloc_size,
                                   v3d_u32* tilesX,
                                   v3d_u32* tilesY)
{
    const v3d_u32 tile_width = msaa ? 32 : 64;  /* ogles2: 4x MSAA, one 32-bpp target */
    const v3d_u32 tile_height = msaa ? 32 : 64;
    const v3d_u32 layer_count = 1;         /* no layered rendering yet */
    const v3d_u32 tsda_per_tile_size = 256; /* 64 on V3D ver < 40; this project targets V3D 4.2 */
    v3d_u32 size;

    *tilesX = divRoundUp(width, tile_width);
    *tilesY = divRoundUp(height, tile_height);

    /* zbuffer: matches the shape used by an earlier library by the same author.
     *
     * The trailing factor is BYTES PER PIXEL of the depth format, and it must
     * track V3D_OUTPUT_IMAGE_FORMAT_* / V3D_INTERNAL_TYPE_DEPTH* in
     * gl_FramePresent (context.c): 2 for D16, 4 for D32F.
     *
     * Why D32F rather than D16: D16 loses a 1.0 world-unit separation between
     * z=300 and z=1000 under a typical first-person game frustum -- well
     * inside real map scale.
     *
     * Why D32F and not D24, which is the same 4 bytes: on precision the two
     * are close -- a float has 2^23 values in [0.5,1) and D24 has exactly the
     * same 2^24/2 there, so they are IDENTICAL across the far field where
     * perspective depth crowds everything; the float's extra
     * precision all sits near 0, in the near field that already had plenty.
     * D32F is equal-or-better everywhere and keeps the door open for
     * reversed-Z later (clear to 0, GEQUAL, far->0), which is where a float
     * buffer genuinely beats an integer one -- that would be a much larger
     * change, touching the depth convention in the driver and every game.
     *
     * PLATFORM PRECEDENT: D16 is BELOW the Amiga baseline, not at it.
     * Warp3D's R200 driver allocates 4 bytes per pixel (24-bit Z, 8-bit
     * stencil) by default and only drops to 16 when an env/config flag asks
     * or an app requests W3D_H_ZBUFFER with W3D_H_FAST, i.e. 16-bit is the
     * explicit DEGRADED option. Warp3D's software renderer uses a float
     * buffer outright. Base MiniGL never sets W3D_H_ZBUFFER at all, so every
     * MiniGL app gets the driver default -- 24-bit on R200 hardware. So a
     * 4-byte Z buffer matches the platform norm rather than exceeding it.
     *
     * The V3D_ALIGN_UP(...,64) terms are the tile alignment and are NOT
     * optional. They are independent of the depth format.
     *
     * The tiling divisor is the same for both formats:
     * strideorub is align(height,8)/8, derived from
     * 2 * v3d_utile_height(cpp), and MESA's v3d_utile_height returns 4 for
     * BOTH cpp=2 and cpp=4 -- so the UIF block height is 8 either way. Only
     * v3d_utile_width differs (8 for cpp=2, 4 for cpp=4), which the hardware
     * handles itself. */
    *zbuffer_size = V3D_ALIGN_UP(width, 64) * V3D_ALIGN_UP(height, 64)
                    * (v3d_u32)((zbuffer_bits == 16) ? 2 : 4);

    /* tile_state (TSDA): purely tile-count-dependent, matches the earlier library exactly */
    *tile_state_size = layer_count * (*tilesY) * (*tilesX) * tsda_per_tile_size;

    /* tile_alloc: matches MESA's alloc_tile_state() exactly --
     * NOT the earlier library, which adds an extra "+= 1024*1024" on top of this same
     * formula. That extra margin isn't needed once OOM spill handling exists (see v3d_frame.h). */
    size = layer_count * (*tilesX) * (*tilesY) * 64;
    size = V3D_ALIGN_UP(size, 4096);
    size += 8192;
    size += 512 * 1024;
    *tile_alloc_size = size;
}

v3d_u32 g_mglv3d_bin_spills = 0;
v3d_u32 g_mglv3d_bin_spill_fails = 0;
v3d_u32 g_mglv3d_state_buf_grows = 0;
v3d_u32 g_mglv3d_frames_dropped = 0;
v3d_u32 g_mglv3d_retire_leaks = 0;

/* RETIRE LIST -- blocks the GPU may still read: spill blocks
 * handed to the binner, and state_buf blocks replaced by v3d_cl_claim_grow.
 * Each carries the sequence number of the job that uses it (s_build_seq when
 * it was added); v3d_frame_retire releases it once a render wait for that job
 * or a later one has SUCCEEDED -- the texture park list's rule and place
 * (v3d_texture_drain_parked, MGLFlushPendingRender).
 *
 * Why a sequence tag and not "everything on the list": the frame being BUILT
 * adds deferred blocks, and MGLFlushPendingRender can run mid-build (GLFinish,
 * readback); those blocks belong to a job not yet submitted and must stay.
 * A dropped frame never increments s_build_seq, so its blocks simply retire
 * with the next submitted job -- nothing names them, so that is safe.
 *
 * Process-global and never reset, like ogles2_job_gen and the texture
 * park list: the driver is single-context, and v3d_frame_end empties the list
 * at teardown. */
/* ogles2: v3d_retire_entry and the list itself are in V3DFrame now
 * (v3d_frame.h); the s_ names below became frame-> fields. */

/* Room for one entry more: twice the list when it is full. 0: no memory. */
static int retire_room(V3DDevice* device, V3DFrame* frame)
{
    struct ExecBase* const SysBase = device->sysbase;
    v3d_retire_entry* e;
    int n, i;
    if (frame->retire_count < frame->retire_size)
        return 1;
    n = frame->retire_size ? 2 * frame->retire_size : V3D_RETIRE_FIRST;
    if (!(e = AllocVec((ULONG)n * sizeof(*e), MEMF_ANY)))
        return 0;
    for (i = 0; i < frame->retire_count; i++)
        e[i] = frame->retire[i];
    if (frame->retire)
        FreeVec(frame->retire);
    frame->retire = e;
    frame->retire_size = n;
    return 1;
}

/* A new spill block: 4096-aligned like the tile_alloc pool it extends, and
 * cache-flushed ONCE, over the whole allocation before alignment moves
 * hostptr -- the same order as v3d_context_init's pools. Without the flush,
 * dirty lines from AllocVec's MEMF_CLEAR could later be evicted over tile
 * lists the binner has written. The CPU never touches the block again, so
 * pooled reuse needs no flush. */
static int alloc_spill_block(V3DDevice* device, v3d_mem* m)
{
    struct ExecBase* const SysBase = device->sysbase;
    v3d_uintptr raw, aligned;
    v3d_u32 delta;

    if (v3d_mem_alloc(device, m, V3D_SPILL_BLOCK_SIZE + 4096) < 0)
        return 0;
    {
        ULONG len = (ULONG)m->size;
        CachePreDMA(m->hostptr, &len, 0);
    }
    raw     = (v3d_uintptr)m->hostptr;
    aligned = V3D_ALIGN_UP(raw, 4096);
    delta   = (v3d_u32)(aligned - raw);
    m->busaddr = V3D_ALIGN_UP(m->busaddr, 4096);
    m->hostptr = (void*)aligned;
    m->size   -= delta;                  /* v3d_mem_free subtracts ->size */
    device->BytesAllocated -= delta;
    return 1;
}

void v3d_frame_begin(V3DFrame* frame, v3d_u32 tilesX, v3d_u32 tilesY)
{
    frame->tilesX = tilesX;
    frame->tilesY = tilesY;
    frame->spill_count = 0;
    /* Called at context init and, after v3d_frame_end emptied the list, at
     * resize: the list is empty either way. */
    frame->retire = 0;
    frame->retire_count = frame->retire_size = 0;
    frame->build_seq = 1;
    frame->render_seq = 0;
    frame->job_spills = 0;
}

void v3d_frame_end(V3DDevice* device, V3DFrame* frame)
{
    struct ExecBase* const SysBase = device->sysbase;
    int i;
    for (i = 0; i < frame->retire_count; i++)
    {
        v3d_mem_free(device, &frame->retire[i].mem);
    }
    if (frame->retire)
        FreeVec(frame->retire);
    frame->retire = 0;
    frame->retire_count = frame->retire_size = 0;
    for (i = 0; i < frame->spill_count; i++)
    {
        v3d_mem_free(device, &frame->spill_blocks[i]);
    }
    frame->spill_count = 0;
    frame->job_spills = 0;
}

/* ogles2: see v3d_frame.h. */
int v3d_frame_park_init(V3DDevice* device, V3DFrame* frame)
{
    struct ExecBase* const SysBase = device->sysbase;
    /* A frame of 64 x 64, one tile, started and flushed: the packets every
     * job's binning list starts and ends with, as bytes (little-endian). */
    static const v3d_u8 cl[] = {
        v3d_OP_NUMBER_OF_LAYERS, 1 - 1,
        v3d_OP_TILE_BINNING_MODE_CFG, 0, 0, 0, 0, 64 - 1, 0, 64 - 1, 0, /* 64-byte blocks, one 32-bit target */
        v3d_OP_FLUSH_VCD_CACHE,
        v3d_OP_OCCLUSION_QUERY_COUNTER, 0, 0, 0, 0, /* none */
        v3d_OP_START_TILE_BINNING,
        v3d_OP_FLUSH
    };
    v3d_u8* p;
    v3d_u32 i;
    ULONG len;

    if (v3d_mem_alloc(device, &frame->park_mem, V3D_PARK_POOL + 64 + 4096) < 0)
        return -1;
    frame->park_pool = (v3d_u32)V3D_ALIGN_UP((v3d_uintptr)frame->park_mem.hostptr, 4096);
    frame->park_list = frame->park_pool + V3D_PARK_POOL;
    frame->park_end = frame->park_list + sizeof(cl);
    p = (v3d_u8*)(v3d_uintptr)frame->park_list;
    for (i = 0; i < sizeof(cl); i++)
        p[i] = cl[i];
    len = (ULONG)frame->park_mem.size;
    CachePreDMA(frame->park_mem.hostptr, &len, 0);
    return 0;
}

void v3d_frame_park_free(V3DDevice* device, V3DFrame* frame)
{
    v3d_mem_free(device, &frame->park_mem);
}

void v3d_frame_binning_job_begin(V3DFrame* frame)
{
    frame->job_spills = 0;
}

void v3d_frame_render_submitted(V3DFrame* frame)
{
    frame->render_seq = frame->build_seq++;
}

void v3d_frame_retire(V3DDevice* device, V3DFrame* frame)
{
    v3d_frame_retire_upto(device, frame, frame->render_seq);
}

void v3d_frame_retire_upto(V3DDevice* device, V3DFrame* frame, v3d_u32 seq)
{
    int i = 0;
    while (i < frame->retire_count)
    {
        if ((int)(frame->retire[i].seq - seq) <= 0)
        {
            v3d_mem m = frame->retire[i].mem;
            int spill = frame->retire[i].is_spill;

            frame->retire[i] = frame->retire[--frame->retire_count];   /* swap-remove; re-test slot i */
            if (spill && frame->spill_count < V3D_SPILL_POOL) /* ogles2: the pool, not the per-job cap */
                frame->spill_blocks[frame->spill_count++] = m;
            else
                v3d_mem_free(device, &m);
            continue;
        }
        i++;
    }
}

v3d_mem* v3d_frame_add_spill_block(V3DDevice* device, V3DFrame* frame)
{
    v3d_retire_entry* e;

    if (frame->job_spills >= V3D_MAX_SPILL_BLOCKS || !retire_room(device, frame))
    {
        g_mglv3d_bin_spill_fails++;
        return 0;
    }

    e = &frame->retire[frame->retire_count];
    if (frame->spill_count > 0)
    {
        e->mem = frame->spill_blocks[--frame->spill_count];
    }
    else if (!alloc_spill_block(device, &e->mem))
    {
        g_mglv3d_bin_spill_fails++;
        return 0;
    }
    e->seq = frame->build_seq;
    e->is_spill = 1;
    frame->retire_count++;
    frame->job_spills++;
    g_mglv3d_bin_spills++;
    return &e->mem;
}

void v3d_frame_defer_free(V3DDevice* device, V3DFrame* frame, v3d_mem* mem)
{
    if (!retire_room(device, frame))
    {
        g_mglv3d_retire_leaks++;
        E(("v3d_frame_defer_free: no memory for the retire list -- leaking a %lu-byte block rather than freeing it early\n",
           (ULONG)mem->size));
        return;
    }
    frame->retire[frame->retire_count].mem = *mem;
    frame->retire[frame->retire_count].seq = frame->build_seq;
    frame->retire[frame->retire_count].is_spill = 0;
    frame->retire_count++;
}
