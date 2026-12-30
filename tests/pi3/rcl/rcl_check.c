/*
 * vc4core's render lists (job.c, build_rcl) read back on the PC, without a
 * GPU: for every mix of what a target loads, stores and clears, each tile's
 * packets against the order Linux gives them (vc4_render_cl.c, emit_tile): one
 * load at a time, each run by the tile's coordinates and a store in None mode
 * before the next; the coordinates, the first tile's wait for the binner, the
 * branch; then the stores, the coordinates before each but the first, the
 * clears off in all but the last and the end of frame in the last tile's last.
 *   bash tests/pi3/rcl/build.sh        (-v: prints one target's list)
 * MIT licence (LICENSE).
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vc4core.h"
#include "vc4_os.h"

/* ---- the OS below vc4core: plain memory, bus addresses from 0xc0000000 ---- */
static uint32_t next_bus = 0xc0000000u;
int vc4_mem_alloc(struct vc4_mem *m, uint32_t size)
{
    memset(m, 0, sizeof(*m));
    m->cpu = calloc(1, size);
    m->size = size;
    m->bus = next_bus;
    next_bus += (size + 4095) & ~4095u;
    return m->cpu ? 0 : -1;
}
void vc4_mem_free(struct vc4_mem *m) { free(m->cpu); memset(m, 0, sizeof(*m)); }
void vc4_os_flush(const void *p, uint32_t n) { (void)p; (void)n; }
void vc4_os_log(const char *fmt, ...) { (void)fmt; }
uint64_t vc4_os_time_us(void) { return 0; }
void vc4_os_forbid(void) {}
void vc4_os_permit(void) {}
uint32_t vc4_os_read(uint32_t r) { (void)r; return 0; }
void vc4_os_write(uint32_t r, uint32_t v) { (void)r; (void)v; }
uint32_t vc4_read(uint32_t r) { (void)r; return 0; }
void vc4_write(uint32_t r, uint32_t v) { (void)r; (void)v; }
int vc4_reset(const char *why) { (void)why; return 0; }
uint32_t vc4_pools_overflow(struct vc4_pools *p, uint32_t n, uint32_t *size) { (void)p; (void)n; (void)size; return 0; }

/* ---- a list as lines ---- */

static char got[1 << 16], want[1 << 16];
static size_t len;
static char *to;
static void put(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    len += (size_t)vsnprintf(to + len, sizeof(got) - len, fmt, a);
    va_end(a);
}
static uint32_t le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* The list from its first tile on (what comes before it: the clears, the mode) */
static int decode(const struct vc4_job *job)
{
    const uint8_t *p = job->rcl.block[0].cpu, *e = job->rcl.next;
    int in = 0;
    while (p < e) {
        uint32_t a;
        switch (*p) {
        case 1: p += 1; break;
        case 8: put("wait\n"); p += 1; break;
        case 17: put("branch %x\n", le(p + 1)); p += 5; break;
        case 24: put("store resolved\n"); p += 1; break;
        case 25: put("store resolved, end\n"); p += 1; break;
        case 26: case 27:
            a = le(p + 1);
            put("%s full %x%s%s%s%s\n", *p == 26 ? "store" : "load", a & ~15u, a & 1 ? " no colour" : "", a & 2 ? " no zs" : "",
                a & 4 ? " no clear" : "", a & 8 ? " end" : "");
            p += 5;
            break;
        case 28: { /* bits: Mesa's v3d_packet_v21.xml */
            uint32_t noclear = p[2] >> 5;
            a = le(p + 3);
            if (!(p[1] & 7))
                put("store none%s%s\n", noclear ? " no clear" : "", a & 8 ? " end" : "");
            else
                put("store %s %x%s%s\n", (p[1] & 7) == 1 ? "colour" : "zs", a & ~15u, noclear ? " no clear" : "", a & 8 ? " end" : "");
            p += 7;
            break;
        }
        case 29: put("load %s %x\n", (p[1] & 7) == 1 ? "colour" : "zs", le(p + 3) & ~15u); p += 7; break;
        case 113: p += 11; in = 1; len = 0; to[0] = 0; break;
        case 114: p += 14; break;
        case 115: put("coords %d %d\n", p[1], p[2]); p += 3; break;
        default: printf("FAIL: packet %d at byte %ld\n", *p, (long)(p - job->rcl.block[0].cpu)); return 0;
        }
    }
    return in;
}

enum { NONE, GENERAL, FULL };

static void expect(const struct vc4_job *job, int lc, int lz, int sc_full, int sc, int sz)
{
    const struct vc4_target *t = &job->target;
    int x, y;
    for (y = 0; y < job->tiles_y; y++)
        for (x = 0; x < job->tiles_x; x++) {
            uint32_t full = 16384u * (uint32_t)(y * job->tiles_x + x);
            int last = x == job->tiles_x - 1 && y == job->tiles_y - 1, left = !!sc_full + (sz != NONE) + sc, n = left;
            if (lc == FULL)
                put("load full %x no zs\n", t->color_full_load + full);
            else if (lc)
                put("load colour %x\n", t->color.bus);
            if (lz) {
                if (lc)
                    put("coords %d %d\nstore none no clear\n", x, y);
                if (lz == FULL)
                    put("load full %x no colour\n", t->zs.bus + full);
                else
                    put("load zs %x\n", t->zs.bus);
            }
            put("coords %d %d\n", x, y);
            if (!x && !y)
                put("wait\n");
            put("branch %x\n", job->pools->talloc + (uint32_t)(y * job->tiles_x + x) * 32);
            if (!n)
                put("store none%s\n", last ? " end" : "");
            if (sc_full) {
                left--;
                put("store full %x no zs%s%s\n", t->color_full_store + full, left ? " no clear" : "", !left && last ? " end" : "");
            }
            if (sz) {
                if (left != n)
                    put("coords %d %d\n", x, y);
                left--;
                if (sz == FULL)
                    put("store full %x no colour%s%s\n", t->zs.bus + full, left ? " no clear" : "", !left && last ? " end" : "");
                else
                    put("store zs %x%s%s\n", t->zs.bus, left ? " no clear" : "", !left && last ? " end" : "");
            }
            if (sc) {
                if (left != n)
                    put("coords %d %d\n", x, y);
                put("store resolved%s\n", last ? ", end" : "");
            }
        }
}

int main(int argc, char **argv)
{
    struct vc4_pools pools;
    struct vc4_job job;
    int lc, lz, scf, sc, sz, checks = 0, wrong = 0;
    (void)argv;
    memset(&pools, 0, sizeof(pools));
    pools.tiles_x = pools.tiles_y = 40;
    pools.talloc = 0xd0000000u;
    pools.talloc_size = 1 << 20;
    pools.tsda = 0xd8000000u;
    if (vc4_job_init(&job) < 0)
        return 20;
    for (lc = NONE; lc <= FULL; lc++)
        for (lz = NONE; lz <= FULL; lz++)
            for (scf = 0; scf < 2; scf++)
                for (sc = 0; sc < 2; sc++)
                    for (sz = NONE; sz <= FULL; sz++) {
                        struct vc4_target t;
                        int msaa = lc == FULL || lz == FULL || scf || sz == FULL;
                        if ((lz == FULL && sz == GENERAL) || (lz == GENERAL && sz == FULL) || (msaa && (lz == GENERAL || sz == GENERAL)))
                            continue; /* one image, one way; with 4x MSAA in full */
                        memset(&t, 0, sizeof(t));
                        t.width = 70;
                        t.height = 40;
                        t.msaa = (uint8_t)msaa;
                        t.color.bus = 0xe0000000u;
                        t.zs.bus = 0xe1000000u;
                        t.zs_full = lz == FULL || sz == FULL;
                        t.color_full_load = lc == FULL ? 0xe2000000u : 0;
                        t.color_full_store = scf ? 0xe3000000u : 0;
                        t.load = (uint8_t)((lc ? VC4_COLOR : 0) | (lz ? VC4_ZS : 0));
                        t.store = (uint8_t)((sc ? VC4_COLOR : 0) | (sz ? VC4_ZS : 0));
                        t.clear = (uint8_t)((lc ? 0 : VC4_COLOR) | (lz ? 0 : VC4_ZS));
                        if (vc4_job_begin(&job, &t, &pools) < 0 || vc4_job_end_lists(&job) < 0)
                            return 20;
                        to = got;
                        len = 0;
                        if (!decode(&job))
                            return 20;
                        to = want;
                        len = 0;
                        want[0] = 0;
                        expect(&job, lc, lz, scf, sc, sz);
                        checks++;
                        if (strcmp(got, want)) {
                            if (!wrong++)
                                printf("loads %d %d, stores full %d colour %d zs %d: the list is\n%s\nand should be\n%s\n", lc, lz, scf,
                                       sc, sz, got, want);
                        } else if (argc > 1 && lc == FULL && lz == FULL && scf && sc && sz == FULL) {
                            printf("%s", got);
                        }
                    }
    printf("%s: render lists, %d targets, %d wrong\n", wrong ? "FAIL" : "PASS", checks, wrong);
    return wrong != 0;
}
