/*
 * The default framebuffer's surface (plan section 7.2), for ogles2's tags:
 *
 *   OGLES2_CCT_MODEID     fullscreen: our own screen in that mode, plus a
 *                         borderless backdrop window for input; with
 *                         OGLES2_CCT_PISTORM_BUFFERS 2 or 3, screen buffers
 *                         flipped by ChangeScreenBuffer (below)
 *   OGLES2_CCT_WINDOW     the application's window: we render into an
 *                         offscreen 32-bit bitmap and ClipBlit it on swap;
 *                         a window that is its private screen's whole size
 *                         (SDL's fullscreen) we render straight into, as
 *                         into a screen of our own (window_is_screen)
 *   OGLES2_CCT_BITMAP     the application's bitmap: we render into it, the
 *                         application presents it
 *   none of them          our own window on the default public screen,
 *                         OGLES2_CCT_PISTORM_WIDTH x _HEIGHT (default 640x480)
 *
 * The render target is locked only for one frame (cybergraphics.library:
 * "DON'T lock the bitmap longer than for one frame. DON'T use any library
 * calls while the bitmap is locked!"): ogles2_display_lock before the job's
 * tile stores, ogles2_display_unlock after its render has finished.
 *
 * Written for ogles2; PI3_PLAN P2 step 8 rewrote the parts that had come
 * from PiStorm3D (the screen's depth, the windows' tags, the copy to a
 * window).
 *
 * MIT licence (LICENSE).
 */
#include <string.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <graphics/displayinfo.h>
#include <cybergraphx/cybergraphics.h>
#include <utility/tagitem.h>
#include <dos/var.h>
#include <dos/dostags.h>
#include <dos/dosextens.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <proto/utility.h>
#include <libraries/ogles2.h>
#include "ogles2_internal.h"
#include "backend.h"

#define NO_MODE ((ULONG)INVALID_ID)

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;
struct Library *CyberGfxBase;

/* Opened on first use (a library that only tests state needs no display). */
BOOL ogles2_display_libs_open(void)
{
    BOOL ok;
    ObtainSemaphore(&OGLES2LibBase->lock);
    if (!IntuitionBase)
        IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR) "intuition.library", 39);
    if (!GfxBase)
        GfxBase = (struct GfxBase *)OpenLibrary((STRPTR) "graphics.library", 39);
    if (!CyberGfxBase)
        CyberGfxBase = OpenLibrary((STRPTR) "cybergraphics.library", 41);
    ok = IntuitionBase && GfxBase && CyberGfxBase;
    ReleaseSemaphore(&OGLES2LibBase->lock);
    if (!ok)
        ogles2_log("display: needs intuition 39, graphics 39 and cybergraphics 41 "
                   "(have 0x%08lx 0x%08lx 0x%08lx)", (ULONG)IntuitionBase, (ULONG)GfxBase,
                   (ULONG)CyberGfxBase);
    return ok;
}

/* Library expunge (exec runs it under Forbid; CloseLibrary is allowed). */
void ogles2_display_libs_close(void)
{
    if (CyberGfxBase) {
        CloseLibrary(CyberGfxBase);
        CyberGfxBase = 0;
    }
    if (GfxBase) {
        CloseLibrary((struct Library *)GfxBase);
        GfxBase = 0;
    }
    if (IntuitionBase) {
        CloseLibrary((struct Library *)IntuitionBase);
        IntuitionBase = 0;
    }
}

/* The store writes RGBA8 bytes; with the R/B swap they land as BGRA. Those
 * are the two 32-bit layouts V3D can produce. */
static int store_swap_for(ULONG pixfmt, int *rb_swap)
{
    if (pixfmt == PIXFMT_BGRA32) {
        *rb_swap = 1;
        return 1;
    }
    if (pixfmt == PIXFMT_RGBA32) {
        *rb_swap = 0;
        return 1;
    }
    return 0;
}

/* Probe the render bitmap once (lock, read, unlock): 4 bytes per pixel in a
 * layout the tile store can write. */
static BOOL probe_bitmap(struct OGLES2Display *d)
{
    ULONG pixfmt = 0, bprow = 0, base = 0;
    APTR lock = LockBitMapTags(d->bitmap, LBMI_PIXFMT, (ULONG)&pixfmt, LBMI_BYTESPERROW,
                               (ULONG)&bprow, LBMI_BASEADDRESS, (ULONG)&base, TAG_DONE);
    if (!lock) {
        ogles2_log("display: the render bitmap cannot be locked (not an RTG bitmap?)");
        return FALSE;
    }
    UnLockBitMap(lock);
    if (bprow < (ULONG)d->width * 4 || !store_swap_for(pixfmt, &d->rb_swap)) {
        ogles2_log("display: render bitmap pixel format %ld, %ld bytes per row for width %ld: "
                   "needs 32-bit BGRA or RGBA", pixfmt, bprow, (ULONG)d->width);
        return FALSE;
    }
    /* Kept: VC4's first job sizes its frame by the row before any lock
     * (ogles2/vc4/job_vc4.c); each lock reads it again. */
    d->bprow = bprow;
    ogles2_log("display: render bitmap at 0x%08lx, %ld bytes a row: %s", base, bprow,
               (ULONG)(ogles2_device_gpu_reachable(base, bprow * (ULONG)d->height) ? "in memory the GPU reaches"
                                                                                  : "NOT in memory the GPU reaches"));
    return TRUE;
}

/* An offscreen 32-bit bitmap like the window's screen, for window mode. */
static struct BitMap *alloc_render_bitmap(UWORD w, UWORD h, struct BitMap *friend_bm)
{
    struct BitMap *bm = AllocBitMap(w, h, 32, BMF_MINPLANES | BMF_DISPLAYABLE, friend_bm);
    ULONG pixfmt;
    int swap;

    if (bm) {
        pixfmt = GetCyberMapAttr(bm, CYBRMATTR_PIXFMT);
        if (store_swap_for(pixfmt, &swap))
            return bm;
        FreeBitMap(bm);
    }
    /* The friend is not a 32-bit layout (a 16-bit Workbench, say): ask for
     * BGRA32 explicitly. ClipBlit converts on presentation. */
    return AllocBitMap(w, h, 32, BMF_MINPLANES | BMF_SPECIALFMT | SHIFT_PIXFMT(PIXFMT_BGRA32), 0);
}

static void blank_pointer(struct Window *w)
{
    static UWORD __chip blank[6]; /* sprite data: two words header, one empty line, two words end */
    if (w)
        SetPointer(w, blank, 1, 1, 0, 0);
}

/* Opens a screen in `mode`. RTG drivers disagree about the SA_Depth of a
 * 32-bit mode: its colour bits (24), what the mode reports, or 32. A depth
 * a driver does not take fails with OSERR_TOODEEP; any other error is a
 * real one. Each of the three is tried once, in that order. */
static struct Screen *open_screen(struct OGLES2Display *d, ULONG mode, ULONG *err)
{
    ULONG depth[3];
    struct Screen *s = 0;
    int i, j;
    depth[0] = 24;
    depth[1] = GetCyberIDAttr(CYBRIDATTR_DEPTH, mode);
    depth[2] = 32;
    for (i = 0; i < 3 && !s; i++) {
        for (j = 0; j < i && depth[j] != depth[i]; j++)
            ;
        if (j < i)
            continue; /* that depth was tried already */
        *err = 0;
        s = OpenScreenTags(0, SA_DisplayID, mode, SA_Depth, depth[i], SA_Width, (ULONG)d->width,
                           SA_Height, (ULONG)d->height, SA_Quiet, TRUE, SA_ShowTitle, FALSE,
                           SA_Draggable, FALSE, SA_ErrorCode, (ULONG)err, TAG_DONE);
        if (!s && *err != OSERR_TOODEEP)
            break;
    }
    return s;
}

static BOOL open_fullscreen(struct OGLES2Display *d, ULONG mode)
{
    ULONG err = 0;
    struct TagItem input[7];

    if (!IsCyberModeID(mode)) {
        ogles2_log("display: mode 0x%08lx is not an RTG mode", mode);
        return FALSE;
    }
    if (!store_swap_for(GetCyberIDAttr(CYBRIDATTR_PIXFMT, mode), &d->rb_swap)) {
        ogles2_log("display: mode 0x%08lx has pixel format %ld, needs 32-bit BGRA or RGBA", mode,
                   GetCyberIDAttr(CYBRIDATTR_PIXFMT, mode));
        return FALSE;
    }
    if (!d->width || !d->height) {
        d->width = (UWORD)GetCyberIDAttr(CYBRIDATTR_WIDTH, mode);
        d->height = (UWORD)GetCyberIDAttr(CYBRIDATTR_HEIGHT, mode);
    }
    if (!(d->screen = open_screen(d, mode, &err))) {
        ogles2_log("display: OpenScreen of mode 0x%08lx failed (error %ld)", mode, err);
        return FALSE;
    }
    d->own_screen = TRUE;
    /* The program's input on its screen: a window behind everything, as
     * large as the screen, without borders, active, with mouse moves and
     * the right button reported. */
    input[0].ti_Tag = WA_CustomScreen;
    input[0].ti_Data = (ULONG)d->screen;
    input[1].ti_Tag = WA_Left;
    input[1].ti_Data = 0;
    input[2].ti_Tag = WA_Top;
    input[2].ti_Data = 0;
    input[3].ti_Tag = WA_Width;
    input[3].ti_Data = (ULONG)d->screen->Width;
    input[4].ti_Tag = WA_Height;
    input[4].ti_Data = (ULONG)d->screen->Height;
    input[5].ti_Tag = WA_Flags;
    input[5].ti_Data = WFLG_BACKDROP | WFLG_BORDERLESS | WFLG_ACTIVATE | WFLG_RMBTRAP | WFLG_REPORTMOUSE;
    input[6].ti_Tag = TAG_DONE;
    input[6].ti_Data = 0;
    d->input_window = OpenWindowTagList(0, input);
    blank_pointer(d->input_window);
    d->bitmap = d->screen->RastPort.BitMap; /* render straight into the screen */
    return TRUE;
}

/* A screen other programs may open windows on: the Workbench, or any in the
 * public screen list. */
static BOOL is_public_screen(struct Screen *s)
{
    struct List *l;
    struct Node *n;
    BOOL pub = FALSE;
    if ((s->Flags & SCREENTYPE) == WBENCHSCREEN)
        return TRUE;
    l = LockPubScreenList(); /* no Intuition calls until unlocked */
    if (!l)
        return TRUE; /* cannot tell: the copy */
    for (n = l->lh_Head; n->ln_Succ; n = n->ln_Succ)
        if (((struct PubScreenNode *)n)->psn_Screen == s) {
            pub = TRUE;
            break;
        }
    UnlockPubScreenList();
    return pub;
}

/* Two BitMap structures of the same pixels. Once a screen has been through
 * ChangeScreenBuffer, its going behind another screen puts its embedded
 * BitMap (&s->BitMap) into its RastPort and its RasInfo: the same memory as
 * the bitmap it was opened with, which its windows keep (seen without this
 * library too). */
static BOOL same_pixels(struct BitMap *a, struct BitMap *b)
{
    ULONG at[2] = { 0, 0 };
    int k;
    if (a == b)
        return TRUE;
    for (k = 0; k < 2; k++) {
        APTR lock = LockBitMapTags(k ? b : a, LBMI_BASEADDRESS, (ULONG)&at[k], TAG_DONE);
        if (!lock)
            return FALSE;
        UnLockBitMap(lock);
    }
    return at[0] && at[0] == at[1];
}

/* A window that is all of a private screen (SDL's fullscreen: a borderless
 * window at 0,0 of its custom screen's size): the screen's bitmap is the
 * window's inner area, so the GPU renders straight into it, as into a
 * screen of our own -- no offscreen bitmap, no ClipBlit, and the swap
 * returns once the render is submitted (job.c, may_defer). The screen must
 * be 32-bit BGRA or RGBA, else the copy converts as before. Whatever opens
 * over the window later (a requester) is drawn over by the next frame, as
 * on a screen of our own; nothing but the program's own windows can open
 * on a private screen. ENV:OGLES2/WindowCopy 1 keeps the copy. */
static BOOL window_is_screen(struct Window *w)
{
    struct Screen *s = w->WScreen;
    struct BitMap *bm = s->RastPort.BitMap;
    char var[4];
    int swap;

    if (w->LeftEdge || w->TopEdge || w->Width != s->Width || w->Height != s->Height ||
        w->BorderLeft || w->BorderTop || w->BorderRight || w->BorderBottom ||
        (w->Flags & (WFLG_GIMMEZEROZERO | WFLG_SUPER_BITMAP)))
        return FALSE;
    if (!GetCyberMapAttr(bm, CYBRMATTR_ISCYBERGFX) ||
        !store_swap_for(GetCyberMapAttr(bm, CYBRMATTR_PIXFMT), &swap) || !same_pixels(w->RPort->BitMap, bm))
        return FALSE;
    if (GetVar((STRPTR) "OGLES2/WindowCopy", (STRPTR)var, sizeof(var), GVF_GLOBAL_ONLY) > 0 &&
        var[0] == '1')
        return FALSE;
    return !is_public_screen(s);
}

static BOOL open_window_target(struct OGLES2Display *d, struct Window *w)
{
    d->window = w;
    d->screen = w->WScreen;
    d->width = (UWORD)(w->Width - w->BorderLeft - w->BorderRight);
    d->height = (UWORD)(w->Height - w->BorderTop - w->BorderBottom);
    if (window_is_screen(w)) {
        d->bitmap = d->screen->RastPort.BitMap; /* not ours: never freed */
        d->direct = TRUE;
        return TRUE;
    }
    d->bitmap = alloc_render_bitmap(d->width, d->height, w->RPort->BitMap);
    if (!d->bitmap) {
        ogles2_log("display: no %ldx%ld offscreen bitmap", (ULONG)d->width, (ULONG)d->height);
        return FALSE;
    }
    d->own_bitmap = TRUE;
    InitRastPort(&d->rastport);
    d->rastport.BitMap = d->bitmap;
    return TRUE;
}

/* No window, bitmap or mode given: a window of ours on the default public
 * screen, its inner area the requested size, 30 pixels in from the
 * screen's top left corner, titled, movable and depth-arranged, with the
 * program's input (mouse moves, the right button). */
static BOOL open_own_window(struct OGLES2Display *d)
{
    struct Window *w;
    struct TagItem t[10];
    struct Screen *pub = LockPubScreen(0);
    if (!pub)
        return FALSE;
    t[0].ti_Tag = WA_Title;
    t[0].ti_Data = (ULONG) "ogles2";
    t[1].ti_Tag = WA_PubScreen;
    t[1].ti_Data = (ULONG)pub;
    t[2].ti_Tag = WA_Left;
    t[2].ti_Data = 30;
    t[3].ti_Tag = WA_Top;
    t[3].ti_Data = 30;
    t[4].ti_Tag = WA_InnerWidth;
    t[4].ti_Data = (ULONG)d->width;
    t[5].ti_Tag = WA_InnerHeight;
    t[5].ti_Data = (ULONG)d->height;
    t[6].ti_Tag = WA_DragBar;
    t[6].ti_Data = TRUE;
    t[7].ti_Tag = WA_DepthGadget;
    t[7].ti_Data = TRUE;
    t[8].ti_Tag = WA_Flags;
    t[8].ti_Data = WFLG_RMBTRAP | WFLG_REPORTMOUSE | WFLG_ACTIVATE;
    t[9].ti_Tag = TAG_DONE;
    t[9].ti_Data = 0;
    w = OpenWindowTagList(0, t);
    UnlockPubScreen(0, pub); /* an open window keeps its screen open */
    if (!w) {
        ogles2_log("display: cannot open a %ldx%ld window", (ULONG)d->width, (ULONG)d->height);
        return FALSE;
    }
    d->own_window = TRUE;
    return open_window_target(d, w);
}

/* aglSetBitmap: an application-bitmap display renders into another bitmap
 * from the next frame (its size may differ). Unlocked: between jobs. */
BOOL ogles2_display_set_bitmap(struct OGLES2Display *d, struct BitMap *bitmap)
{
    struct OGLES2Display old = *d;
    if (!bitmap || !d->bitmap || d->window || d->own_screen || d->own_bitmap) {
        ogles2_log("aglSetBitmap: %s", (ULONG)(bitmap ? "the context was not created with OGLES2_CCT_BITMAP"
                                                      : "no bitmap"));
        return FALSE;
    }
    d->bitmap = bitmap;
    d->width = (UWORD)GetBitMapAttr(bitmap, BMA_WIDTH);
    d->height = (UWORD)GetBitMapAttr(bitmap, BMA_HEIGHT);
    if (d->width < 1 || d->height < 1 || d->width > 4096 || d->height > 4096 || !probe_bitmap(d)) {
        ogles2_log("aglSetBitmap: bitmap 0x%08lx (%ldx%ld) refused, the old one stays", (ULONG)bitmap,
                   (ULONG)d->width, (ULONG)d->height);
        *d = old;
        return FALSE;
    }
    return TRUE;
}

/* aglSetParams2(OGLES2_CCT_WINDOW): a window-mode display renders into
 * another window, or into the same one at its new size, from the next frame
 * (SDL does this when it recreates or resizes its window). A new offscreen
 * bitmap of the window's inner size, or the screen's bitmap for a window
 * that is all of its screen (window_is_screen); on failure the display is
 * as before. The old bitmap is not freed: the caller frees it
 * (ogles2_display_drop) or goes back to the old display. Between jobs (the
 * caller finishes the running one). */
BOOL ogles2_display_set_window(struct OGLES2Display *d, struct Window *w)
{
    struct OGLES2Display old = *d;
    if (!w || !d->window || d->own_window || d->own_screen || !(d->own_bitmap || d->direct)) {
        ogles2_log("aglSetParams2: OGLES2_CCT_WINDOW: %s",
                   (ULONG)(w ? "the context was not created with OGLES2_CCT_WINDOW" : "no window"));
        return FALSE;
    }
    if (w == d->window && (UWORD)(w->Width - w->BorderLeft - w->BorderRight) == d->width &&
        (UWORD)(w->Height - w->BorderTop - w->BorderBottom) == d->height)
        return TRUE; /* the same window at the same size */
    d->bitmap = 0;
    d->own_bitmap = FALSE;
    d->direct = FALSE;
    if (!open_window_target(d, w) || d->width < 1 || d->height < 1 || d->width > 4096 ||
        d->height > 4096 || !probe_bitmap(d)) {
        ogles2_log("aglSetParams2: window 0x%08lx (%ldx%ld) refused, the old one stays", (ULONG)w,
                   (ULONG)d->width, (ULONG)d->height);
        if (d->own_bitmap && d->bitmap)
            FreeBitMap(d->bitmap);
        *d = old;
        return FALSE;
    }
    return TRUE;
}

/* The offscreen bitmap of a display left behind (ogles2_display_set_window). */
void ogles2_display_drop(struct OGLES2Display *d)
{
    if (d->own_bitmap && d->bitmap)
        FreeBitMap(d->bitmap);
    d->bitmap = 0;
}

/* ---- vsync (plan 7.2) ----
 * The swap waits for the display's refresh and then lets the frame out: on
 * a screen of our own the frame's render is submitted right after the wait
 * (frame.c) and the GPU writes the screen from the top, faster than the
 * display scans it out (a 640x480 frame in 1-4 ms against 16.7), so no
 * tearing, and the CPU builds the next frame while the GPU renders this
 * one; in a window the copy (ClipBlit) follows the wait.
 *
 * Why this way (M6 run 9, m6_flip, the developer watching): WaitTOF and
 * WaitBOVP follow the HDMI refresh (16.7 ms) and sleep (a priority -1
 * counter kept 96% of an idle system's rounds through them).
 * ChangeScreenBuffer and ScrollVPort take a whole refresh per call, at times
 * busy-waiting it (a priority-20 process flipping in a loop froze the
 * A1200; Quake III with screen buffers 60 fps falling to 30; later runs
 * flipped only every second refresh, 30 fps).
 *
 * The task waits at priority 10 at least, until its frame is submitted:
 * woken at priority 0 behind a busy task of the same priority, it was late
 * for about 2 refreshes a second (m6_flip, 20-23 of 600 flips late at 0,
 * 0-2 at 10).
 *
 * The vsync report of 2026-11 (VsyncTest: now and then a swap 33 ms although
 * the frame was ready 15 ms early) and tests/vsync/vsync_probe (package
 * vsync-1) found otherwise on the station's VideoCore.card 1.5 and
 * rtg.library 43.787, HDMI at 1920x1080 60 Hz: WaitBOVP spins (the idle
 * counter kept 1% of its rounds) until the HVS's line (below) is the
 * display's height, which it is for about 117 us a refresh; a task that
 * does not run in those 117 us (another task, an interrupt) spins a
 * refresh more: 30 of 1200 waits at priority 0 on an idle system. WaitTOF
 * follows the chipset's 50 Hz, unrelated to the HDMI. So on a screen of
 * our own the wait reads the HVS's frame counter: it changes as the
 * picture ends, and a task that runs late still sees that it did
 * (hvs_wait). */
#define REFRESH_WAIT_PRI 10

static void boost(struct OGLES2Display *d)
{
    struct Task *me = FindTask(0);
    if (!d->boosted && me->tc_Node.ln_Pri < REFRESH_WAIT_PRI) {
        d->boost_pri = me->tc_Node.ln_Pri;
        d->boosted = me;
        SetTaskPri(me, REFRESH_WAIT_PRI);
    }
}

/* The Pi 4's display scaler (HVS), its channel 1 (HDMI0), the one
 * VideoCore.card reads for GetVBeamPos and to measure the refresh:
 * SCALER_DISPCTRL1 (bit 31 on, bits 11:0 the output's lines) and
 * SCALER_DISPSTAT1 (bits 11:0 the line the HVS outputs, bits 17:12 a frame
 * counter). Only read. On the station (vsync_probe HVS): the counter moves
 * once a refresh as the line goes from the last (1080) to 0; the line then
 * stays at 7 for about 660 us (the vertical blank) and runs on at one per
 * 15 us. */
#define HVS_REG(off) (*(volatile ULONG *)(0xF2400000 + (off)))
#define HVS_LINE(s) ((s)&0xfff)
#define HVS_FRAME(s) ((UBYTE)(((s) >> 12) & 63))

static ULONG hvs_le(ULONG v)
{
    return (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24);
}

static ULONG hvs_stat(void)
{
    return hvs_le(HVS_REG(0x58));
}

/* The time of the counter's next change from f, FALSE if none in limit us. */
static BOOL hvs_change(UBYTE f, ULONG limit, ULONG *t)
{
    ULONG t0 = ogles2_clock_us();
    for (;;) {
        ULONG s = hvs_stat(), now = ogles2_clock_us();
        if (HVS_FRAME(s) != f) {
            *t = now;
            return TRUE;
        }
        if (now - t0 > limit)
            return FALSE;
    }
}

/* At the first wait: is the counter there and moving? Two refreshes of
 * the same length (within 300 us), between 20 and 200 Hz. */
static void hvs_probe(struct OGLES2Display *d)
{
    ULONG ctrl, lines, t1, t2, t3, p1 = 0, p2 = 0;
    int k;
    d->vs_state = -1;
    /* The Pi 3 (the VC4 backend): its HVS not looked at yet, WaitBOVP as
     * before (docs/PI3_PLAN.md, "Plan: ogles3's vsync fix", step 3,
     * postponed): nothing of the HVS read there. */
    if (ogles2_backend->device == 21) {
        ogles2_log("vsync: VC4, WaitBOVP");
        return;
    }
    ctrl = hvs_le(HVS_REG(0x50));
    lines = ctrl & 0xfff;
    if ((ctrl & 0x80000000UL) && lines >= 200 && lines <= 4096) {
        for (k = 0; k < 3; k++) {
            if (!hvs_change(HVS_FRAME(hvs_stat()), 60000, &t1) || !hvs_change(HVS_FRAME(hvs_stat()), 60000, &t2) ||
                !hvs_change(HVS_FRAME(hvs_stat()), 60000, &t3))
                break;
            p1 = t2 - t1;
            p2 = t3 - t2;
            if (p1 >= 5000 && p1 <= 50000 && (p1 > p2 ? p1 - p2 : p2 - p1) <= 300) {
                d->vs_period = p1 < p2 ? p1 : p2;
                d->vs_lines = (UWORD)lines;
                d->vs_state = 1;
                break;
            }
        }
    }
    if (d->vs_state > 0)
        ogles2_log("vsync: the HVS's frame counter, a refresh of %lu us, %lu lines", d->vs_period, lines);
    else
        ogles2_log("vsync: no HVS frame counter (DISPCTRL1 %08lx, refreshes of %lu and %lu us): WaitBOVP",
                   ctrl, p1, p2);
}

/* Sleeps us microseconds (timer.device); FALSE if it could not. */
static BOOL sleep_us(ULONG us)
{
    struct MsgPort port;
    struct timerequest tr;
    BYTE sig = AllocSignal(-1);
    BOOL ok = FALSE;
    if (sig < 0)
        return FALSE;
    memset(&port, 0, sizeof(port));
    port.mp_Node.ln_Type = NT_MSGPORT;
    port.mp_Flags = PA_SIGNAL;
    port.mp_SigBit = (UBYTE)sig;
    port.mp_SigTask = FindTask(0);
    port.mp_MsgList.lh_Head = (struct Node *)&port.mp_MsgList.lh_Tail;
    port.mp_MsgList.lh_TailPred = (struct Node *)&port.mp_MsgList.lh_Head;
    memset(&tr, 0, sizeof(tr));
    tr.tr_node.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    tr.tr_node.io_Message.mn_ReplyPort = &port;
    tr.tr_node.io_Message.mn_Length = sizeof(tr);
    if (!OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest *)&tr, 0)) {
        tr.tr_node.io_Command = TR_ADDREQUEST;
        tr.tr_time.tv_secs = us / 1000000;
        tr.tr_time.tv_micro = us % 1000000;
        DoIO((struct IORequest *)&tr);
        CloseDevice((struct IORequest *)&tr);
        ok = TRUE;
    }
    FreeSignal(sig);
    return ok;
}

/* A refresh's start, or its picture's top eighth. The counter moves a
 * moment before the line goes from the last to 0 (a read between the two
 * caught it there: vsync-2), so the last line is the start too. */
static BOOL hvs_at_top(struct OGLES2Display *d, ULONG s)
{
    return HVS_LINE(s) < (ULONG)(d->vs_lines / 8) || HVS_LINE(s) >= d->vs_lines;
}

/* The refresh the frame goes out at: the counter's next change. At
 * priority 10 from here (asleep too: woken, the task runs before those
 * below 10); sleeps to about a millisecond before the change (the time left
 * from the line, a little short: lines of the vertical blank counted too),
 * then reads the counter. A refresh that began after the last frame went
 * out, its scan still at the top (hvs_at_top), is the one: this task did
 * not run when it began (WaitBOVP spun a refresh more then). One whose scan
 * is further on is let go (the frame would tear): the next. */
static void hvs_wait(struct OGLES2Display *d)
{
    ULONG s = hvs_stat(), start = ogles2_clock_us();
    UBYTE f0 = HVS_FRAME(s);
    d->vs_waits++;
    boost(d);
    if (d->vs_have_last && f0 != d->vs_last && hvs_at_top(d, s)) {
        d->vs_at_once++;
    } else {
        for (;;) {
            ULONG line;
            s = hvs_stat();
            if (HVS_FRAME(s) != f0) {
                if (hvs_at_top(d, s))
                    break;
                d->vs_slept_through++;
                if (HVS_LINE(s) > d->vs_through_line)
                    d->vs_through_line = HVS_LINE(s);
                f0 = HVS_FRAME(s);
                start = ogles2_clock_us(); /* the limit below is from the counter's last move */
                continue;
            }
            if (ogles2_clock_us() - start > 3 * d->vs_period)
                break; /* the counter stopped (the display): no hang */
            line = HVS_LINE(s);
            if (line < d->vs_lines) {
                ULONG left = (d->vs_lines - line) * (d->vs_period / (d->vs_lines + d->vs_lines / 10));
                if (left > 1500 && sleep_us(left - 1000))
                    continue;
            }
        }
    }
    if (HVS_LINE(s) > 16 && HVS_LINE(s) < d->vs_lines) { /* past the vertical blank's stop at line 7 */
        d->vs_late++;
        if (HVS_LINE(s) > d->vs_max_line)
            d->vs_max_line = HVS_LINE(s);
    }
    d->vs_last = HVS_FRAME(s);
    d->vs_have_last = TRUE;
}

void ogles2_display_wait_refresh(struct OGLES2Display *d)
{
    if ((d->own_screen || d->direct) && d->screen) {
        if (!d->vs_state)
            hvs_probe(d);
        if (d->vs_state > 0) {
            hvs_wait(d);
            return;
        }
        boost(d);
        WaitBOVP(&d->screen->ViewPort); /* the screen's own refresh */
        return;
    }
    boost(d);
    WaitTOF();
}

/* The frame submitted: the task's own priority again. */
void ogles2_display_wait_done(struct OGLES2Display *d)
{
    if (d->boosted) {
        SetTaskPri(d->boosted, d->boost_pri);
        d->boosted = 0;
    }
}

/* aglSetParams2's VSYNC. */
void ogles2_display_set_vsync(struct OGLES2Display *d, BOOL on)
{
    d->vsync = on;
}

/* ---- screen buffers (OGLES2_CCT_PISTORM_BUFFERS; plan 7.2, "Page flipping
 * revisited") ----
 * On a screen of our own, two or three bitmaps from AllocScreenBuffer: the
 * GPU renders into a hidden one, which ChangeScreenBuffer shows once its
 * render is done (RKRM's protocol), and the next frame goes into the next
 * buffer once the flip that replaced it has sent its safe message, or is
 * seen on display before that (flip_shown).
 * Measured with VideoCore.card 2.0 (m6_flip ways 3, 4, 7, m6_fliptime):
 * ChangeScreenBuffer sleeps to the next blank, where the new picture
 * starts, and its messages come a blank later (with the card patched,
 * dev/videocore-card, at that first blank): waited for, two buffers gave
 * half the refresh rate, so flip_shown looks at the HVS. With older cards
 * each call busy-waits a refresh (M6 run 9).
 *
 * The flip task: that sleep on the program's task, after a wait for the
 * frame's render, halved Doom 3's frame rate (the CPU's frame, the GPU's
 * and the flip's sleep one after another: about 40 ms). So the calls are
 * made by a process of the display's own, a priority above the program's:
 * aglSwapBuffers queues the buffer with the frame number of its render and
 * returns; the task waits for that render (the backend's render_done) and
 * flips. It asks seldom, asleep for most of what the last render took:
 * asking each millisecond took 4-5 ms a frame from Doom 3 (2026-12-06).
 * The program meanwhile builds the next frame, into the next buffer, which
 * it waits for (ogles2_display_ready) until the flip that replaced it is
 * safe, as before. The replies still come to the program's port; a flip
 * refused 200 times (a millisecond apart) has its messages put there by
 * the task, as if it had been shown. A preserved colour, which the next
 * frame copies with the CPU, has the render waited for in aglSwapBuffers, and
 * only the flip on the task; not where the next frame's job loads it from the
 * buffer it is in (VC4, ogles2_display_shown_stays). Without a process to
 * start it from (the program's task is not one) the flips stay on the
 * program's task.
 *
 * The messages come to one port and are told apart by address; the port
 * has no signal of its own: a wait borrows one of the waiting task's, so a
 * context may be swapped or destroyed from another task than the one that
 * made it. */

#ifdef OGLES2_FLIP_TRACE
/* j a job of the screen begins to be flushed, f its predecessor's render
 * done, r/R the buffer waited for/had, k the render started, q the flip
 * queued; on the flip task: t taken, d its render done, c/C
 * ChangeScreenBuffer called/back (C's value: 100 more if replies wait). */
#define TRACE_N 1000
static struct {
    ULONG t;
    char what;
    UBYTE v;
} trace_ev[TRACE_N];
static int trace_n;
static ULONG trace_flips;
void ogles2_flip_trace(char what, int v)
{
    Forbid();
    if (what == 'q')
        trace_flips++;
    if (((trace_flips >= 600 && trace_n < TRACE_N / 2) || (trace_flips >= 3600 && trace_n < TRACE_N))) {
        trace_ev[trace_n].t = ogles2_clock_us();
        trace_ev[trace_n].what = what;
        trace_ev[trace_n].v = (UBYTE)v;
        trace_n++;
    }
    Permit();
}
#endif

/* The replies so far: each one's buffer marked. */
static void sb_collect(struct OGLES2Display *d)
{
    struct Message *m;
    int k;
    while ((m = GetMsg(d->sb_port)) != 0)
        for (k = 0; k < d->nbuf; k++) {
            if (m == &d->fl_shown[k])
                d->sb_pend_show[k] = FALSE;
            else if (m == &d->sb[k]->sb_DBufInfo->dbi_SafeMessage)
                d->sb_pend_safe[k] = d->sb_pend_show[k] = FALSE;
            else if (m == &d->sb[k]->sb_DBufInfo->dbi_DispMessage)
                d->sb_pend_disp[k] = FALSE;
        }
}

/* Sleeps until a reply comes (one may have come already). */
static void sb_wait_reply(struct OGLES2Display *d)
{
    struct MsgPort *p = d->sb_port;
    BYTE sig = AllocSignal(-1);
    if (sig < 0) {
        Delay(1); /* no signal free: look again in a tick */
        return;
    }
    Forbid();
    p->mp_SigTask = FindTask(0);
    p->mp_SigBit = (UBYTE)sig;
    p->mp_Flags = PA_SIGNAL;
    SetSignal(0, 1UL << sig);
    if (p->mp_MsgList.lh_TailPred == (struct Node *)&p->mp_MsgList)
        Wait(1UL << sig); /* Forbid is broken while waiting, and back after */
    p->mp_Flags = PA_IGNORE;
    p->mp_SigTask = 0;
    Permit();
    FreeSignal(sig);
}

static BOOL sb_any_pending(const struct OGLES2Display *d)
{
    int k;
    for (k = 0; k < d->nbuf; k++)
        if (d->sb_pend_safe[k] || d->sb_pend_disp[k])
            return TRUE;
    return FALSE;
}

static void sb_wait_all(struct OGLES2Display *d)
{
    sb_collect(d);
    while (sb_any_pending(d)) {
        sb_wait_reply(d);
        sb_collect(d);
    }
}

/* VideoCore.card's version string, for the log: the buffers flip without
 * cost only with its vertical blank interrupt (card_has_blank_irq). */
static void log_card(void)
{
    struct Library *l;
    char id[48];
    id[0] = 0;
    Forbid();
    l = (struct Library *)FindName(&SysBase->LibList, (STRPTR) "VideoCore.card");
    if (l && l->lib_IdString) { /* (no C library here: copied by hand) */
        const char *s = (const char *)l->lib_IdString;
        int i;
        for (i = 0; i < (int)sizeof(id) - 1 && s[i]; i++)
            id[i] = s[i];
        id[i] = 0;
    }
    Permit();
    {
        char *c;
        for (c = id; *c; c++)
            if (*c == '\r' || *c == '\n') {
                *c = 0; /* the first line */
                break;
            }
    }
    ogles2_log("display: the card: %s (screen buffers flip without busy-waiting from VideoCore.card 2.0 on, "
               "or 1.20 for RGB2RTG)",
               (ULONG)(l ? (id[0] ? id : "VideoCore.card, no version string") : "not VideoCore.card"));
}

/* A decimal number at *s, which moves behind it; -1: none there. */
static int card_number(const char **s)
{
    int n = -1;
    while (**s >= '0' && **s <= '9' && n < 1000)
        n = (n < 0 ? 0 : n * 10) + *(*s)++ - '0';
    return n;
}

/* Has the VideoCore.card of this version string the vertical blank
 * interrupt? "VideoCore 2.0 (...)" and later; RGB2RTG's own card, made from
 * 1.5 and numbered on from there, since "VideoCore 1.20 for RGB2RTG (...)". */
static BOOL card_has_blank_irq(const char *id)
{
    static const char name[] = "VideoCore ", fork[] = " for RGB2RTG";
    int i, k, major, minor = 0;
    for (i = 0; i < 32 && id[i]; i++) {
        const char *s = id + i;
        for (k = 0; name[k] && s[k] == name[k]; k++)
            ;
        if (name[k])
            continue;
        s += k;
        major = card_number(&s);
        if (*s == '.') {
            s++;
            minor = card_number(&s);
        }
        if (major != 1)
            return major >= 2;
        for (k = 0; fork[k] && s[k] == fork[k]; k++)
            ;
        return !fork[k] && minor >= 20;
    }
    return FALSE;
}

/* Do flips sleep? A VideoCore.card with the vertical blank interrupt (by its
 * version string: its lib_Version is 1.0 in every version) and the
 * gic400.library, 1.3 or later and open, that its interrupt comes through on
 * the Pi 4. Not seen here: the monitor's tooltype Interrupt=No (RGB2RTG's:
 * VC6_VBLANK_INT=No), which has it busy-wait as before. */
static BOOL card_flips_asleep(void)
{
    struct Library *l, *g;
    BOOL ok = FALSE;
    Forbid();
    l = (struct Library *)FindName(&SysBase->LibList, (STRPTR) "VideoCore.card");
    g = (struct Library *)FindName(&SysBase->LibList, (STRPTR) "gic400.library");
    if (l && l->lib_IdString && g && g->lib_OpenCnt && (g->lib_Version > 1 || (g->lib_Version == 1 && g->lib_Revision >= 3)))
        ok = card_has_blank_irq((const char *)l->lib_IdString);
    Permit();
    return ok;
}

/* The flip task's sleep: us microseconds on its timer request. */
static void flip_sleep(struct timerequest *tr, ULONG us)
{
    tr->tr_node.io_Command = TR_ADDREQUEST;
    tr->tr_time.tv_secs = 0;
    tr->tr_time.tv_micro = us;
    DoIO((struct IORequest *)tr);
}

/* Is buffer b on display? The plane's pointer word in the HVS's display list
 * (VideoCore.card's SetPanning writes it at once) is b's address, and the
 * word after it, where the HVS reads now, lies inside b: the HVS took the
 * pointer, as it does at the start of a frame, and is done with the buffer
 * before. The list is the one the HVS's channel 1 runs, the screen's plane
 * first in it, its pointer the sixth word (unscaled) or the seventh. Pi 4
 * only. Not found there (another card, another layout): FALSE. */
#define HVS_LIST ((volatile ULONG *)0xF2404000)
static BOOL hvs_shows(struct OGLES2Display *d, int b)
{
    ULONG head = hvs_le(HVS_REG(0x24)) & 0xfff, base = d->fl_base[b] & 0x3fffffff, i;
    for (i = head + 5; i <= head + 6 && i < 4095; i++)
        if (hvs_le(HVS_LIST[i]) == (0xC0000000UL | base)) {
            ULONG at = hvs_le(HVS_LIST[i + 1]) & 0x3fffffff;
            return at > base && at < base + d->fl_next_bprow * d->height;
        }
    return FALSE;
}

/* After b's flip: the buffer before it free for the program at once, if the
 * HVS shows b. rtg.library sends the safe message only at the blank after the
 * one the call returned at: with renders near a refresh two frames then took
 * three refreshes (Doom 3: 40 fps, 60 with VideoCore.card patched to send it
 * sooner, dev/videocore-card; 2026-12-06). Not seen at once, again twice,
 * half a millisecond apart (the HVS starts its frame a little after the
 * blank's interrupt); then the safe message decides, as before. */
static void flip_shown(struct OGLES2Display *d, struct timerequest *tr, int b)
{
    int tries;
    if (d->vs_state <= 0 || !d->fl_base[b])
        return;
    for (tries = 0; !hvs_shows(d, b); tries++) {
        if (tries >= 2) {
            d->fl_not_early++;
            return;
        }
        flip_sleep(tr, 500);
    }
    d->fl_early++;
    PutMsg(d->sb_port, &d->fl_shown[b]);
}

/* A new buffer starts in fast memory, where the GPU draws its first frame, and
 * its first flip has rtg.library copy it into the card's, with the CPU: what
 * the CPU's cache still has of it from before that render (AllocScreenBuffer's
 * copy of the screen, a line it shares with other memory) is dropped first.
 * Else that frame showed the new screen's grey in places (A1200, 2026-12-28,
 * m1_clear: pixels at the picture's end; with the whole buffer read into the
 * cache before the render, two fifths of it). Left: the line at its end that
 * other memory shares, up to 15 pixels, if the CPU wrote there during the
 * render. Later the display alone reads the buffer. */
static void before_first_flip(struct OGLES2Display *d, int b)
{
    ULONG len = d->bprow * d->height;
    if (!(d->fl_flipped & (1 << b)) && d->sb_base[b])
        CachePostDMA((APTR)d->sb_base[b], &len, 0);
}

/* ChangeScreenBuffer on the flip task. rtg.library keeps its lock while the
 * call sleeps to the blank, and LockBitMap on the program's task waited for
 * it: 5.6 ms a lock in Doom 3 (2026-12-05). So the next buffer's address is
 * looked up just before the call, and ogles2_display_lock takes it while the
 * call runs. Only once both buffers have been flipped: a new buffer starts
 * in fast memory and its first flip moves it. The log's file is held
 * meanwhile, as in any bitmap lock (log.c): the program's task runs on and
 * may log. Released under Forbid, so that with every line written at once the
 * file is not written here, on this task: the next line does it. */
static BOOL flip_call(struct OGLES2Display *d, int b)
{
    int next = (b + 1) % d->nbuf;
    UBYTE both = (UBYTE)((1 << b) | (1 << next));
    ULONG t0, base = 0, bprow = 0;
    BOOL ok;
    ogles2_log_hold(TRUE);
    if ((d->fl_flipped & both) == both) {
        APTR lock = LockBitMapTags(d->sb[next]->sb_BitMap, LBMI_BYTESPERROW, (ULONG)&bprow, LBMI_BASEADDRESS,
                                   (ULONG)&base, TAG_DONE);
        if (lock)
            UnLockBitMap(lock);
        else
            base = 0;
    }
    d->fl_base[next] = base; /* for next's own flip: flip_shown */
    Forbid();
    d->fl_next = (UBYTE)next;
    d->fl_next_base = base;
    d->fl_next_bprow = bprow;
    d->fl_calling = base != 0;
    Permit();
    before_first_flip(d, b);
    ogles2_flip_trace('c', b);
    t0 = ogles2_clock_us();
    ok = ChangeScreenBuffer(d->screen, d->sb[b]) != 0;
    d->fl_calling = FALSE;
    Forbid();
    ogles2_log_hold(FALSE);
    Permit();
    ogles2_flip_trace('C', b + (d->sb_port->mp_MsgList.lh_TailPred != (struct Node *)&d->sb_port->mp_MsgList ? 100 : 0));
    d->fl_call_us += (double)(ULONG)(ogles2_clock_us() - t0);
    d->fl_calls++;
    if (ok) {
        d->fl_flipped |= (UBYTE)(1 << b);
        d->sb_shown = (UBYTE)b;
    }
    return ok;
}

/* One queued flip, on the flip task: the frame's render finished (2 s at
 * most: a render that never ends is the program's to report), then shown. */
static void flip_one(struct OGLES2Display *d, struct timerequest *tr, int b, UBYTE frame, BOOL wait, ULONG tq)
{
    int tries;
    ogles2_flip_trace('t', b);
    if (wait && !ogles2_backend->render_done(frame)) {
        ULONG t0 = ogles2_clock_us();
        while (!ogles2_backend->render_done(frame)) {
            if ((ULONG)(ogles2_clock_us() - t0) > 2000000) {
                d->fl_timeouts++;
                break;
            }
            /* Each wake-up takes time from the program: first asleep for
             * 7/8 of what the last render took, then an eighth at a time
             * (1 to 4 ms). */
            {
                ULONG gone = ogles2_clock_us() - tq, want = d->fl_est - d->fl_est / 8, us = d->fl_est / 8;
                us = us < 1000 ? 1000 : us > 4000 ? 4000 : us;
                if (gone + us < want)
                    us = want - gone;
                flip_sleep(tr, us);
                d->fl_polls++;
            }
        }
        d->fl_est = ogles2_clock_us() - tq;
        if (d->fl_est > 100000)
            d->fl_est = 100000;
        d->fl_render_waits++;
        d->fl_render_us += (double)(ULONG)(ogles2_clock_us() - t0);
    }
    ogles2_flip_trace('d', b);
    for (tries = 0; !flip_call(d, b); tries++) {
        if (tries >= 200) {
            /* Not shown: its messages back as if it had been, so that the
             * program's waits for them end. */
            d->sb_refused++;
            PutMsg(d->sb_port, &d->sb[b]->sb_DBufInfo->dbi_SafeMessage);
            PutMsg(d->sb_port, &d->sb[b]->sb_DBufInfo->dbi_DispMessage);
            return;
        }
        flip_sleep(tr, 1000); /* an earlier flip still under way */
    }
    flip_shown(d, tr, b);
}

/* One look at a render, for ENV:OGLES2/Buffers auto: is it still running
 * au_limit after its start (tq)? One wake-up, no polling. */
#define FLIP_LOOK 0xff /* in fl_buf: a look, no flip */
static void flip_look(struct OGLES2Display *d, struct timerequest *tr, UBYTE frame, ULONG tq)
{
    ULONG gone = ogles2_clock_us() - tq;
    BOOL over;
    if (gone < d->au_limit)
        flip_sleep(tr, d->au_limit - gone);
    over = !ogles2_backend->render_done(frame);
    d->au_seen = (UBYTE)(d->au_seen << 1 | (over ? 1 : 0));
    if (over)
        d->au_over++;
    d->au_looks++;
}

/* The flip task's process: its display in tc_UserData (set before
 * CTRL_F); CTRL_E: flips queued; CTRL_C: end (once the queue is empty). */
static void flip_task(void)
{
    struct Task *me = FindTask(0);
    struct OGLES2Display *d;
    struct MsgPort *port;
    struct timerequest *tr = 0;
    Wait(SIGBREAKF_CTRL_F);
    d = (struct OGLES2Display *)me->tc_UserData;
    port = CreateMsgPort();
    if (port)
        tr = (struct timerequest *)CreateIORequest(port, sizeof(*tr));
    if (tr && OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest *)tr, 0)) {
        DeleteIORequest((struct IORequest *)tr);
        tr = 0;
    }
    d->fl_ok = tr != 0;
    Signal(d->fl_reply, 1UL << d->fl_reply_sig);
    if (tr) {
        for (;;) {
            Wait(SIGBREAKF_CTRL_E | SIGBREAKF_CTRL_C);
            for (;;) {
                int b;
                UBYTE frame;
                BOOL wait;
                ULONG tq;
                Forbid();
                if (!d->fl_count) {
                    d->fl_busy = FALSE;
                    Permit();
                    break;
                }
                b = d->fl_buf[d->fl_head];
                frame = d->fl_frame[d->fl_head];
                wait = d->fl_wait[d->fl_head];
                tq = d->fl_t[d->fl_head];
                d->fl_head = (UBYTE)((d->fl_head + 1) & 3);
                d->fl_count--;
                d->fl_busy = TRUE;
                Permit();
                if (b == FLIP_LOOK)
                    flip_look(d, tr, frame, tq);
                else
                    flip_one(d, tr, b, frame, wait, tq);
            }
            if (d->fl_quit)
                break;
        }
        CloseDevice((struct IORequest *)tr);
        DeleteIORequest((struct IORequest *)tr);
    }
    if (port)
        DeleteMsgPort(port);
    /* Forbidden till the process has ended (dos ends it on return): the
     * display may go as soon as its owner wakes. */
    Forbid();
    Signal(d->fl_reply, 1UL << d->fl_reply_sig);
}

/* Started with the buffers, from a process only (CreateNewProc). */
static void flip_task_start(struct OGLES2Display *d)
{
    struct Task *me = FindTask(0);
    struct Process *p;
    BYTE sig, pri;
    if (d->fl_task || me->tc_Node.ln_Type != NT_PROCESS)
        return;
    sig = AllocSignal(-1);
    if (sig < 0)
        return;
    d->fl_reply = me;
    d->fl_reply_sig = sig;
    d->fl_ok = d->fl_quit = d->fl_busy = FALSE;
    d->fl_head = d->fl_count = 0;
    d->fl_calling = FALSE;
    d->fl_flipped = 0;
    d->fl_est = 0;
    pri = me->tc_Node.ln_Pri < 127 ? (BYTE)(me->tc_Node.ln_Pri + 1) : 127;
    p = CreateNewProcTags(NP_Entry, (ULONG)flip_task, NP_Name, (ULONG) "ogles2 screen buffer flips", NP_Priority,
                          (ULONG)(LONG)pri, NP_StackSize, 8192, TAG_DONE);
    if (p) {
        p->pr_Task.tc_UserData = d;
        Signal(&p->pr_Task, SIGBREAKF_CTRL_F);
        Wait(1UL << sig);
        if (d->fl_ok)
            d->fl_task = &p->pr_Task;
        else
            Wait(1UL << sig); /* it has ended */
    }
    FreeSignal(sig);
}

/* Every queued flip made, then the task ended. */
static void flip_task_stop(struct OGLES2Display *d)
{
    BYTE sig;
    if (!d->fl_task)
        return;
    while (d->fl_count || d->fl_busy)
        if (!sleep_us(1000))
            Delay(1);
    while ((sig = AllocSignal(-1)) < 0)
        Delay(1);
    d->fl_reply = FindTask(0);
    d->fl_reply_sig = sig;
    d->fl_quit = TRUE;
    SetSignal(0, 1UL << sig);
    Signal(d->fl_task, SIGBREAKF_CTRL_C);
    Wait(1UL << sig);
    FreeSignal(sig);
    d->fl_task = 0;
    if (d->fl_render_waits || d->fl_timeouts)
        ogles2_log("display: the flip task waited for %lu renders, %lu us on average, in %lu sleeps (%lu given up "
                   "after 2 s)",
                   d->fl_render_waits, (ULONG)(d->fl_render_us / (d->fl_render_waits ? d->fl_render_waits : 1)),
                   d->fl_polls, d->fl_timeouts);
    if (d->fl_calls)
        ogles2_log("display: the flip task: %lu ChangeScreenBuffer calls, %lu us on average (asleep to the blank)",
                   d->fl_calls, (ULONG)(d->fl_call_us / d->fl_calls));
    d->fl_render_waits = d->fl_timeouts = d->fl_calls = d->fl_polls = 0;
    d->fl_render_us = d->fl_call_us = 0;
}

BOOL ogles2_display_flips_on_task(const struct OGLES2Display *d)
{
    return d->fl_task != 0;
}

/* ENV:OGLES2/Buffers auto still on one buffer: its end. */
static void auto_stop(struct OGLES2Display *d)
{
    if (!d->au_on)
        return;
    flip_task_stop(d);
    d->au_on = FALSE;
    ogles2_log("display: buffers auto: one buffer kept (%lu of %lu frames looked at too long for it; renders over %lu us are)", d->au_over,
               d->au_looks, d->au_limit);
}

static void close_buffers(struct OGLES2Display *d)
{
    int k;
    auto_stop(d);
    if (!d->nbuf)
        return;
    flip_task_stop(d);
    sb_wait_all(d);
    /* The screen's own bitmap on display again before the buffers go. */
    if (d->sb_shown != 0 && ChangeScreenBuffer(d->screen, d->sb[0])) {
        d->sb_pend_safe[0] = d->sb_pend_disp[0] = TRUE;
        sb_wait_all(d);
    }
    for (k = d->nbuf - 1; k >= 0; k--)
        if (d->sb[k])
            FreeScreenBuffer(d->screen, d->sb[k]);
    if (d->sb_flips)
        ogles2_log("display: %lu flips of %ld screen buffers, %lu refused, %lu swaps with nothing drawn (not "
                   "flipped); %lu waits for a buffer off the display, %lu us on average; %lu pictures copied "
                   "(preserved colour), %lu loaded by the GPU",
                   d->sb_flips, (ULONG)d->nbuf, d->sb_refused, d->sb_skipped, d->sb_waits,
                   (ULONG)(d->sb_waits ? d->sb_wait_us / d->sb_waits : 0), d->sb_copies, d->sb_loads);
#ifdef OGLES2_FLIP_TRACE
    for (k = 0; k < trace_n; k++)
        ogles2_log("trace %lu %lc %ld", trace_ev[k].t - trace_ev[0].t, (ULONG)trace_ev[k].what, (ULONG)trace_ev[k].v);
    trace_n = 0;
    trace_flips = 0;
#endif
    if (d->fl_early || d->fl_not_early)
        ogles2_log("display: %lu flips seen on display by the HVS, the buffer before free at once; %lu not seen (the "
                   "safe message waited for)",
                   d->fl_early, d->fl_not_early);
    d->fl_early = d->fl_not_early = 0;
    if (d->sb_locks)
        ogles2_log("display: %lu locks of a screen buffer, %lu us on average, %lu more spared during a flip; %lu "
                   "moves by rtg.library",
                   d->sb_locks, (ULONG)(d->sb_lock_us / d->sb_locks), d->fl_spared, d->sb_moves);
    d->sb_locks = d->sb_moves = d->fl_spared = 0;
    d->sb_lock_us = 0;
    for (k = 0; k < 3; k++)
        d->sb_base[k] = 0;
    d->fl_flipped = 0;
    FreeVec(d->sb_port);
    d->sb_port = 0;
    for (k = 0; k < 3; k++) {
        d->sb[k] = 0;
        d->sb_pend_safe[k] = d->sb_pend_disp[k] = d->sb_pend_show[k] = FALSE;
        d->fl_base[k] = 0;
    }
    d->nbuf = 0;
    d->sb_flips = d->sb_refused = d->sb_skipped = d->sb_waits = d->sb_copies = d->sb_loads = 0;
    d->sb_wait_us = 0;
    d->sb_drawn = FALSE;
    d->sb_copy_from = -1;
    d->sb_from_base = 0;
    d->bitmap = d->screen->RastPort.BitMap;
}

/* The buffers, after the screen's bitmap passed probe_bitmap: each a 32-bit
 * layout the tile store writes, with the screen bitmap's row length (VC4
 * sizes its frame by it). FALSE: none, the screen's bitmap as before. */
static BOOL open_buffers(struct OGLES2Display *d, int n)
{
    struct MsgPort *p;
    int k;
    d->sb_port = p = AllocVec(sizeof(*p), MEMF_PUBLIC | MEMF_CLEAR);
    if (!p)
        return FALSE;
    p->mp_Node.ln_Type = NT_MSGPORT;
    p->mp_Flags = PA_IGNORE;
    p->mp_MsgList.lh_Head = (struct Node *)&p->mp_MsgList.lh_Tail;
    p->mp_MsgList.lh_TailPred = (struct Node *)&p->mp_MsgList.lh_Head;
    d->nbuf = (UBYTE)n;
    for (k = 0; k < n; k++) {
        ULONG pixfmt = 0, bprow = 0, base = 0;
        APTR lock;
        int swap;
        d->sb[k] = AllocScreenBuffer(d->screen, 0, k ? SB_COPY_BITMAP : SB_SCREEN_BITMAP);
        if (!d->sb[k]) {
            ogles2_log("display: AllocScreenBuffer %ld of %ld failed", (ULONG)k + 1, (ULONG)n);
            goto fail;
        }
        d->sb[k]->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort = p;
        d->sb[k]->sb_DBufInfo->dbi_DispMessage.mn_ReplyPort = p;
        lock = LockBitMapTags(d->sb[k]->sb_BitMap, LBMI_PIXFMT, (ULONG)&pixfmt, LBMI_BYTESPERROW, (ULONG)&bprow,
                              LBMI_BASEADDRESS, (ULONG)&base, TAG_DONE);
        if (!lock) {
            ogles2_log("display: screen buffer %ld cannot be locked", (ULONG)k + 1);
            goto fail;
        }
        UnLockBitMap(lock);
        if (bprow != d->bprow || !store_swap_for(pixfmt, &swap) || swap != d->rb_swap) {
            ogles2_log("display: screen buffer %ld: pixel format %ld, %ld bytes a row (the screen: %ld)",
                       (ULONG)k + 1, pixfmt, bprow, d->bprow);
            goto fail;
        }
        ogles2_log("display: screen buffer %ld at 0x%08lx", (ULONG)k + 1, base);
    }
    d->sb_shown = 0;
    d->sb_cur = 1;
    d->sb_copy_from = -1;
    d->sb_drawn = FALSE; /* set by one buffer's jobs too */
    d->bitmap = d->sb[1]->sb_BitMap;
    return TRUE;
fail:
    for (k = n - 1; k >= 0; k--)
        if (d->sb[k]) {
            FreeScreenBuffer(d->screen, d->sb[k]);
            d->sb[k] = 0;
        }
    FreeVec(p);
    d->sb_port = 0;
    d->nbuf = 0;
    return FALSE;
}

/* Can the next frame's job load the colour from the buffer drawn now? Not
 * before that buffer's first flip, which moves it (rtg.library) into the
 * card's memory; its address since is the one this frame was drawn at. */
BOOL ogles2_display_shown_stays(const struct OGLES2Display *d)
{
    return ogles2_backend->loads_shown && d->nbuf > 1 && (d->fl_flipped & (1 << d->sb_cur)) && d->base &&
           !(d->base & 15) && ogles2_backend->gpu_reachable(d->base, d->bprow * d->height);
}

/* The frame drawn (the bitmap unlocked) on display: queued for the flip
 * task, which waits for its render if `wait`; without the task, shown now
 * (its render done). */
void ogles2_display_flip(struct OGLES2Display *d, BOOL preserve, BOOL wait, UBYTE frame)
{
    int b = d->sb_cur;
    ULONG stays = preserve && ogles2_display_shown_stays(d) ? d->base : 0; /* before this flip sets its bit */
    BOOL ok;
    if (d->nbuf < 2)
        return;
    if (!d->sb_drawn) {
        d->sb_skipped++; /* a swap with nothing drawn: the shown picture stays */
        return;
    }
    sb_collect(d);
    if (d->fl_task) {
        int k;
        while (d->fl_count >= 4) /* not with three buffers: ogles2_display_ready waits first */
            if (!sleep_us(1000))
                Delay(1);
        d->sb_pend_safe[b] = d->sb_pend_disp[b] = d->sb_pend_show[b] = TRUE;
        Forbid();
        k = (d->fl_head + d->fl_count) & 3;
        d->fl_buf[k] = (UBYTE)b;
        d->fl_frame[k] = frame;
        d->fl_wait[k] = wait;
        d->fl_t[k] = ogles2_clock_us();
        d->fl_count++;
        Permit();
        ogles2_flip_trace('q', b);
        Signal(d->fl_task, SIGBREAKF_CTRL_E);
    } else {
        before_first_flip(d, b);
        ok = ChangeScreenBuffer(d->screen, d->sb[b]) != 0;
        if (!ok) {
            /* An earlier flip still under way: once all are done, again. */
            sb_wait_all(d);
            ok = ChangeScreenBuffer(d->screen, d->sb[b]) != 0;
        }
        if (!ok) {
            d->sb_refused++; /* this frame not shown; the next goes into the same buffer */
            return;
        }
        d->sb_pend_safe[b] = d->sb_pend_disp[b] = d->sb_pend_show[b] = TRUE;
        d->sb_shown = (UBYTE)b;
        d->fl_flipped |= (UBYTE)(1 << b);
    }
    d->sb_flips++;
    d->sb_cur = (UBYTE)((b + 1) % d->nbuf);
    d->bitmap = d->sb[d->sb_cur]->sb_BitMap;
    d->sb_copy_from = preserve ? (BYTE)b : -1;
    d->sb_from_base = stays;
    d->sb_drawn = FALSE;
}

/* Before the buffer drawn into is written (a job) or read (glReadPixels,
 * glCopyTex*): off the display, and its own messages back (its next flip
 * reuses them). The flip that replaced it is that of the buffer after it.
 * For a preserved colour the shown picture is copied in when the frame's
 * first job needs it (it loads its colour) or the CPU reads it; a job that
 * can load it from the buffer it is in does (sb_from_base stays set). */
void ogles2_display_ready(struct OGLES2Display *d, BOOL need_picture, BOOL for_job)
{
    int b, after;
    if (d->nbuf < 2)
        return;
    b = d->sb_cur;
    after = (b + 1) % d->nbuf;
    sb_collect(d);
    if (d->sb_pend_show[after] || d->sb_pend_safe[b] || d->sb_pend_disp[b]) {
        ULONG t0 = ogles2_clock_us();
        ogles2_flip_trace('r', b * 8 + (d->sb_pend_show[after] ? 1 : 0) + (d->sb_pend_safe[b] ? 2 : 0) +
                                   (d->sb_pend_disp[b] ? 4 : 0));
        while (d->sb_pend_show[after] || d->sb_pend_safe[b] || d->sb_pend_disp[b]) {
            sb_wait_reply(d);
            sb_collect(d);
        }
        ogles2_flip_trace('R', b);
        d->sb_waits++;
        d->sb_wait_us += (double)(ULONG)(ogles2_clock_us() - t0);
    }
    if (d->sb_copy_from >= 0 && !(need_picture && for_job && d->sb_from_base)) {
        int from = d->sb_copy_from;
        d->sb_copy_from = -1;
        d->sb_from_base = 0;
        if (need_picture) {
            /* The GPU wrote it past the CPU's caches: invalidate what the
             * copy reads (as ogles2_display_read), then the copy, its lines
             * written out at once: a read that follows (ogles2_display_read,
             * copy.c) may drop them (Emu68's calls write them out first). */
            ULONG bprow = 0, base = 0, len;
            APTR lock = LockBitMapTags(d->sb[from]->sb_BitMap, LBMI_BYTESPERROW, (ULONG)&bprow, LBMI_BASEADDRESS,
                                       (ULONG)&base, TAG_DONE);
            if (lock) {
                len = bprow * d->height;
                CachePostDMA((APTR)base, &len, 0);
                UnLockBitMap(lock);
            }
            BltBitMap(d->sb[from]->sb_BitMap, 0, 0, d->bitmap, 0, 0, d->width, d->height, 0xC0, 0xFF, 0);
            CacheClearE(0, ~0UL, CACRF_ClearD);
            d->sb_copies++;
        }
    }
}

/* The job that loads the picture from its buffer is built. */
void ogles2_display_shown_loaded(struct OGLES2Display *d)
{
    if (d->sb_from_base) {
        d->sb_copy_from = -1;
        d->sb_from_base = 0;
        d->sb_loads++;
    }
}

void ogles2_display_buffers_off(struct OGLES2Display *d)
{
    close_buffers(d);
}

static BOOL make_buffers(struct OGLES2Display *d)
{
    if (!open_buffers(d, d->sb_want)) {
        ogles2_log("display: %ld screen buffers not to be had: one buffer", (ULONG)d->sb_want);
        return FALSE;
    }
    if (!d->vs_state)
        hvs_probe(d); /* is the HVS there: flip_shown */
    flip_task_start(d);
    ogles2_log("display: %ld screen buffers flipped by ChangeScreenBuffer on %s, %s: no tearing, at most the "
               "refresh rate (vsync is the flips')",
               (ULONG)d->nbuf, (ULONG)(d->own_screen ? "the library's screen" : "the window's private screen"),
               (ULONG)(d->fl_task ? "by a task of their own" : "by the program's task"));
    if (!d->sb_card_logged) {
        d->sb_card_logged = TRUE;
        log_card();
    }
    return TRUE;
}

/* ENV:OGLES2/Buffers auto: one buffer, with the flip task to look at the
 * renders. With one buffer the GPU renders into the picture on display: a
 * render well within a refresh stays ahead of the scan (with vsync), a
 * longer one is seen half done (Doom 3: 14-20 ms at 1280x720, 27 at
 * 1920x1080). Where a flip would busy-wait, and on the Pi 3 (not tried
 * there), one buffer stays. */
static void auto_start(struct OGLES2Display *d)
{
    const char *why = 0;
    if (ogles2_backend->device == 21)
        why = "not on this GPU";
    else if (!card_flips_asleep())
        why = "VideoCore.card 2.0 (or 1.20 for RGB2RTG) and gic400.library 1.3 needed, or later ones";
    else {
        flip_task_start(d);
        if (!d->fl_task)
            why = "no task to look at the renders";
    }
    if (why) {
        ogles2_log("display: buffers auto: one buffer (%s)", (ULONG)why);
        return;
    }
    if (!d->vs_state)
        hvs_probe(d);
    d->au_limit = (d->vs_state > 0 ? d->vs_period : 16667) * 3 / 4;
    d->au_seen = d->au_count = d->au_loads = 0;
    d->au_looks = d->au_over = 0;
    d->au_on = TRUE;
}

/* Where the display takes them: a screen of our own, or a window that is
 * all of its private screen (SDL2's full screen: nothing else draws into
 * that screen, and SDL deletes its context before it closes the window and
 * the screen). */
void ogles2_display_buffers_on(struct OGLES2Display *d)
{
    if (d->sb_want < 2 || d->nbuf || d->au_on)
        return;
    if (!d->own_screen && !d->direct) {
        ogles2_log("display: screen buffers only on a screen of the library's own (OGLES2_CCT_MODEID) or in a "
                   "window that is all of its private screen: one buffer");
        return;
    }
    if (d->sb_auto)
        auto_start(d);
    else
        make_buffers(d);
}

/* Frames in which a program loads say nothing of those it will draw (Quake
 * III's go to 900 ms and then take 10): one in which it loaded something
 * (au_load) is not looked at, unless it does so in every frame, and one over
 * AUTO_LOAD_US, reading files (Doom 3), is not long for a refresh's sake. */
#define AUTO_LOADS 250
#define AUTO_LOAD_US 100000

/* aglSwapBuffers with au_on: every fourth frame's render (running: its
 * frame number) given to the task to look at; TRUE: switch now, half of the
 * last eight looks found the render still running. Without vsync, a frame
 * longer than a refresh (frame_us since the last swap) counts as such a look:
 * its render of the screen may be short, the long ones into textures (Boing
 * 2026), but it starts anywhere in the scan and tears; with vsync it starts
 * at the refresh, ahead of the scan. Frames faster than the refresh keep one
 * buffer, which three would hold to it. The task is idle then, so au_seen is
 * this task's to change. */
BOOL ogles2_display_auto_look(struct OGLES2Display *d, BOOL running, UBYTE frame, ULONG frame_us)
{
    UBYTE s = d->au_seen;
    BOOL load = d->au_load;
    BOOL over = !d->vsync && frame_us > (d->vs_state > 0 ? d->vs_period : 16667) && frame_us <= AUTO_LOAD_US;
    int n = 0;
    d->au_load = FALSE;
    d->au_loads = !load ? 0 : d->au_loads < AUTO_LOADS ? d->au_loads + 1 : AUTO_LOADS;
    for (; s; s = (UBYTE)(s & (s - 1)))
        n++;
    if (n >= 4)
        return TRUE;
    if ((++d->au_count & 3) || (load && d->au_loads < AUTO_LOADS) || d->fl_count || d->fl_busy)
        return FALSE;
    if (over) {
        d->au_seen = (UBYTE)(d->au_seen << 1 | 1);
        d->au_over++;
        d->au_looks++;
    } else if (running) {
        Forbid();
        d->fl_buf[d->fl_head] = FLIP_LOOK;
        d->fl_frame[d->fl_head] = frame;
        d->fl_wait[d->fl_head] = FALSE;
        d->fl_t[d->fl_head] = ogles2_clock_us();
        d->fl_count = 1;
        Permit();
        Signal(d->fl_task, SIGBREAKF_CTRL_E);
    }
    return FALSE;
}

/* The frame's render done: three buffers from the next frame on, till the
 * display closes or changes (no way back: a switch costs two bitmaps made).
 * Preserved colour: the next frame starts from the picture on display. */
void ogles2_display_auto_switch(struct OGLES2Display *d, BOOL preserve)
{
    ULONG t0 = ogles2_clock_us();
    while (d->fl_count || d->fl_busy) /* a look under way: au_limit at most */
        if (!sleep_us(1000))
            Delay(1);
    d->au_on = FALSE;
    ogles2_log("display: buffers auto: three from now on (renders over %lu us, 3/4 of a refresh, or without "
               "vsync frames over a refresh: %lu of the %lu looked at)",
               d->au_limit, d->au_over, d->au_looks);
    if (!make_buffers(d)) {
        flip_task_stop(d);
        return;
    }
    if (preserve)
        d->sb_copy_from = 0;
    ogles2_log("display: buffers auto: the switch took %lu us", ogles2_clock_us() - t0);
}

/* OGLES2_CCT_PISTORM_BUFFERS, else ENV:OGLES2/Buffers: 1, 2 or 3 (the tag's
 * other values were refused at the create), the variable also auto; 1
 * without either. */
#define BUFFERS_AUTO 4
static int buffers_wanted(struct TagItem *tags, const char **from)
{
    struct TagItem *t = FindTagItem(OGLES2_CCT_PISTORM_BUFFERS, tags);
    char var[8];
    if (t) {
        *from = "OGLES2_CCT_PISTORM_BUFFERS";
        return (int)t->ti_Data;
    }
    *from = "ENV:OGLES2/Buffers";
    if (GetVar((STRPTR) "OGLES2/Buffers", (STRPTR)var, sizeof(var), GVF_GLOBAL_ONLY) > 0) {
        if (var[0] >= '1' && var[0] <= '3' && (!var[1] || var[1] == '\n' || var[1] == ' '))
            return var[0] - '0';
        if ((var[0] | 32) == 'a' && (var[1] | 32) == 'u' && (var[2] | 32) == 't' && (var[3] | 32) == 'o' &&
            (!var[4] || var[4] == '\n' || var[4] == ' '))
            return BUFFERS_AUTO;
        ogles2_log("display: ENV:OGLES2/Buffers \"%s\" is not 1, 2, 3 or auto: ignored", (ULONG)var);
    }
    return 1;
}

void ogles2_display_close(struct OGLES2Display *d)
{
    if (d->vs_waits)
        ogles2_log("vsync: %lu waits on the HVS's frame counter; %lu went at once (a refresh had begun), %lu "
                   "slept through a refresh (woken at line %lu at most), %lu returned past the vertical blank "
                   "(at most line %lu)",
                   d->vs_waits, d->vs_at_once, d->vs_slept_through, d->vs_through_line, d->vs_late,
                   d->vs_max_line);
    ogles2_display_unlock(d);
    ogles2_display_wait_done(d);
    close_buffers(d);
    if (d->own_bitmap && d->bitmap)
        FreeBitMap(d->bitmap);
    if (d->input_window) {
        ClearPointer(d->input_window);
        CloseWindow(d->input_window); /* before its screen */
    }
    if (d->own_window && d->window)
        CloseWindow(d->window);
    if (d->own_screen && d->screen)
        CloseScreen(d->screen);
    memset(d, 0, sizeof(*d));
}

BOOL ogles2_display_open(struct OGLES2Display *d, struct TagItem *tags, ULONG *why)
{
    struct Window *window = (struct Window *)GetTagData(OGLES2_CCT_WINDOW, 0, tags);
    struct BitMap *bitmap = (struct BitMap *)GetTagData(OGLES2_CCT_BITMAP, 0, tags);
    ULONG mode = GetTagData(OGLES2_CCT_MODEID, NO_MODE, tags);
    BOOL ok;

    memset(d, 0, sizeof(*d));
    if (mode == NO_MODE)
        mode = GetTagData(OGLES2_CCT_CONTEXT_FOR_MODEID, NO_MODE, tags);
    d->width = (UWORD)GetTagData(OGLES2_CCT_PISTORM_WIDTH, 0, tags);
    d->height = (UWORD)GetTagData(OGLES2_CCT_PISTORM_HEIGHT, 0, tags);
    d->vsync = GetTagData(OGLES2_CCT_VSYNC, FALSE, tags) ? TRUE : FALSE;
    *why = OGLES2_CCE_NO_DISPLAY;

    if (!ogles2_display_libs_open())
        return FALSE;
    if ((window != 0) + (bitmap != 0) + (mode != NO_MODE) > 1) {
        ogles2_log("display: more than one of WINDOW, BITMAP and MODEID given");
        *why = OGLES2_CCE_BAD_TAGS;
        return FALSE;
    }
    if (bitmap) {
        d->bitmap = bitmap;
        d->width = (UWORD)GetBitMapAttr(bitmap, BMA_WIDTH);
        d->height = (UWORD)GetBitMapAttr(bitmap, BMA_HEIGHT);
        ok = TRUE;
    } else if (window) {
        ok = open_window_target(d, window);
    } else if (mode != NO_MODE) {
        ok = open_fullscreen(d, mode);
    } else {
        if (!d->width)
            d->width = 640;
        if (!d->height)
            d->height = 480;
        ok = open_own_window(d);
    }
    if (ok)
        ok = d->width >= 1 && d->height >= 1 && d->width <= 4096 && d->height <= 4096 &&
             probe_bitmap(d);
    if (!ok) {
        ogles2_display_close(d);
        return FALSE;
    }
    {
        const char *from;
        d->sb_want = (UBYTE)buffers_wanted(tags, &from);
        if (d->sb_want == BUFFERS_AUTO) {
            d->sb_auto = TRUE;
            d->sb_want = 3;
            ogles2_log("display: one or three screen buffers, by the renders' time (%s auto)", (ULONG)from);
        } else if (d->sb_want > 1)
            ogles2_log("display: %ld screen buffers asked for (%s)", (ULONG)d->sb_want, (ULONG)from);
        ogles2_display_buffers_on(d);
    }
    ogles2_log("display: %s, %ldx%ld, %s", (ULONG)(bitmap ? "application bitmap" :
                                                d->direct ? "application window, all of its screen (no copy)" :
                                                window ? "application window" :
                                                d->own_screen ? "fullscreen" : "own window"),
               (ULONG)d->width, (ULONG)d->height, (ULONG)(d->rb_swap ? "BGRA" : "RGBA"));
    *why = OGLES2_CCE_OK;
    return TRUE;
}

BOOL ogles2_display_lock(struct OGLES2Display *d)
{
    if (d->lock || d->sb_unlocked)
        return TRUE;
    if (d->nbuf > 1) {
        /* A screen buffer: its time, and whether rtg.library moved it. */
        int b = d->sb_cur;
        ULONG t0;
        Forbid();
        if (d->fl_calling && d->fl_next == b) { /* flip_call */
            d->base = d->fl_next_base;
            d->bprow = d->fl_next_bprow;
            d->sb_unlocked = TRUE;
        }
        Permit();
        if (d->sb_unlocked) {
            d->fl_spared++;
            return TRUE;
        }
        t0 = ogles2_clock_us();
        d->lock = LockBitMapTags(d->bitmap, LBMI_BYTESPERROW, (ULONG)&d->bprow, LBMI_BASEADDRESS,
                                 (ULONG)&d->base, TAG_DONE);
        d->sb_lock_us += (double)(ULONG)(ogles2_clock_us() - t0);
        d->sb_locks++;
        if (d->lock) {
            ogles2_log_hold(TRUE); /* as below; not for a lock spared */
            if (d->sb_base[b] && d->sb_base[b] != d->base && ++d->sb_moves <= 6)
                ogles2_log("display: screen buffer %ld moved from 0x%08lx to 0x%08lx (by rtg.library)", (ULONG)b + 1,
                           d->sb_base[b], d->base);
            d->sb_base[b] = d->base;
        }
        return d->lock != 0;
    }
    d->lock = LockBitMapTags(d->bitmap, LBMI_BYTESPERROW, (ULONG)&d->bprow, LBMI_BASEADDRESS,
                             (ULONG)&d->base, TAG_DONE);
    if (d->lock)
        ogles2_log_hold(TRUE); /* no file I/O inside the bitmap lock */
    return d->lock != 0;
}

/* The GPU writes the render bitmap by DMA, past the CPU's caches: a line
 * the CPU read before keeps the previous frame's bytes (A1200, m4_setbitmap:
 * one pixel of a frame stale now and then). Where the CPU
 * reads the bitmap -- the application's own, or the window's copy -- each
 * job cleans its lines before the render (job.c cleans the whole data
 * cache then, M6) and invalidates them after, while locked (exec's rule for
 * a device writing memory). A fullscreen screen (ours, or the one a window
 * is all of) is read by the display, not the CPU: ogles2_display_read
 * invalidates what it reads, and before_first_flip a new buffer that the CPU
 * is about to copy. */
void ogles2_display_dma(struct OGLES2Display *d, BOOL after)
{
    ULONG len;
    if (!d->lock || d->own_screen || d->direct)
        return;
    len = d->bprow * d->height;
    if (after)
        CachePostDMA((APTR)d->base, &len, 0);
    else
        CachePreDMA((APTR)d->base, &len, 0);
}

void ogles2_display_unlock(struct OGLES2Display *d)
{
    d->sb_unlocked = FALSE;
    if (d->lock) {
        UnLockBitMap(d->lock);
        d->lock = 0;
        ogles2_log_hold(FALSE);
    }
}

void ogles2_display_read(struct OGLES2Display *d, UWORD x, UWORD y, UWORD w, UWORD h, UBYTE *dst,
                         ULONG stride)
{
    struct RastPort rp;
    UWORD r;
    ogles2_display_ready(d, TRUE, FALSE); /* screen buffers: the one drawn into, with its picture */
    if ((d->own_screen || d->direct) && h && ogles2_display_lock(d)) {
        /* The rows y .. y+h-1, bottom-up: in memory from the top one. */
        ULONG len = d->bprow * h;
        CachePostDMA((APTR)(d->base + d->bprow * (ULONG)(d->height - (y + h))), &len, 0);
        ogles2_display_unlock(d);
    }
    InitRastPort(&rp);
    rp.BitMap = d->bitmap;
    for (r = 0; r < h; r++)
        ReadPixelArray(dst + r * stride, 0, 0, stride, &rp, x, (UWORD)(d->height - 1 - (y + r)), w, 1,
                       RECTFMT_RGBA);
}

/* After the frame's render has finished and the bitmap is unlocked. */
void ogles2_display_present(struct OGLES2Display *d)
{
    struct Window *w = d->window;
    WORD x, y, cw, ch;
    if (!w || !d->own_bitmap)
        return; /* fullscreen, and a window that is all of its screen, draw into
                 * the screen (with vsync, after the wait: frame.c); an
                 * application bitmap is the application's to present */
    if (d->vsync)
        WaitTOF(); /* the copy at the refresh */
    /* The window's inner area: inside its borders, as large as it is now;
     * a GimmeZeroZero window's RPort is that area already (SDL opens its
     * windows so), the size the context was made for. */
    if (w->Flags & WFLG_GIMMEZEROZERO) {
        x = y = 0;
        cw = (WORD)d->width;
        ch = (WORD)d->height;
    } else {
        x = w->BorderLeft;
        y = w->BorderTop;
        cw = (WORD)(w->Width - x - w->BorderRight);
        ch = (WORD)(w->Height - y - w->BorderBottom);
    }
    ClipBlit(&d->rastport, 0, 0, w->RPort, x, y, cw, ch, 0xC0); /* minterm 0xC0: a copy */
}
