#ifndef LIBRARIES_OGLES2_H
#define LIBRARIES_OGLES2_H
/*
 * ogles2.library for AmigaOS 3.x on PiStorm (Raspberry Pi 4, V3D 4.2):
 * names, versions, context tags and error codes.
 *
 * Tag NAMES follow AmigaOS 4's ogles2.library so that source written for it
 * compiles unchanged; their VALUES are this library's own (plan section 6.4).
 * The dispatch table is in <libraries/ogles2_dispatch.h> (generated).
 */
#include <exec/types.h>
#include <exec/libraries.h>
#include <utility/tagitem.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OGLES2NAME "ogles2.library"

/* The library version OGLES2Open() asks for, built into the import library; a
 * program that needs a newer one calls OGLES2OpenVersion(). */
#ifndef OGLES2_VERSION
#define OGLES2_VERSION 1
#endif

/* Context creation and parameter tags (aglCreateContext2, aglSetParams2). */
#define OGLES2_CCT_MIN                      (TAG_USER + 0x4f4c0000UL)
#define OGLES2_CCT_WINDOW                   (OGLES2_CCT_MIN + 1)  /* struct Window *: render into it */
#define OGLES2_CCT_MODEID                   (OGLES2_CCT_MIN + 2)  /* ULONG: open a fullscreen screen */
#define OGLES2_CCT_DEPTH                    (OGLES2_CCT_MIN + 3)  /* ULONG: depth bits, 0 = none */
#define OGLES2_CCT_STENCIL                  (OGLES2_CCT_MIN + 4)  /* ULONG: stencil bits, 0 = none */
#define OGLES2_CCT_VSYNC                    (OGLES2_CCT_MIN + 5)  /* BOOL: wait for vertical blank */
#define OGLES2_CCT_SINGLE_GET_ERROR_MODE    (OGLES2_CCT_MIN + 6)  /* BOOL */
#define OGLES2_CCT_GET_WIDTH                (OGLES2_CCT_MIN + 7)  /* ULONG *: receives the width */
#define OGLES2_CCT_GET_HEIGHT               (OGLES2_CCT_MIN + 8)  /* ULONG *: receives the height */
#define OGLES2_CCT_BITMAP                   (OGLES2_CCT_MIN + 9)  /* struct BitMap *: render into it */
#define OGLES2_CCT_SHADER_COMPAT_PATCH      (OGLES2_CCT_MIN + 10) /* BOOL */
#define OGLES2_CCT_CONTEXT_FOR_MODEID       (OGLES2_CCT_MIN + 11) /* ULONG */
#define OGLES2_CCT_RESIZE_VIEWPORT          (OGLES2_CCT_MIN + 12) /* BOOL */
#define OGLES2_CCT_DEBUG_SHADER_LOG         (OGLES2_CCT_MIN + 13) /* BOOL */
#define OGLES2_CCT_SPIRV_OPLINES            (OGLES2_CCT_MIN + 14) /* accepted, ignored */
#define OGLES2_CCT_SPIRV_OPLINES_OFFSET     (OGLES2_CCT_MIN + 15) /* accepted, ignored */
#define OGLES2_CCT_SPIRV_OPTIMIZE           (OGLES2_CCT_MIN + 16) /* accepted, ignored */
#define OGLES2_CCT_SHARE_WITH               (OGLES2_CCT_MIN + 17) /* void *: share objects */
#define OGLES2_CCT_DETECT_UNINITIALIZED_GLSL_VARS (OGLES2_CCT_MIN + 18) /* accepted, ignored */
/* PiStorm-specific tags start here. */
#define OGLES2_CCT_PISTORM_MIN              (OGLES2_CCT_MIN + 0x1000)
/* BOOL, tests only: a context with no surface that does not need a GPU
 * (state only; nothing is drawn, aglSwapBuffers does nothing). Lets the API
 * tests run in an emulator and without opening windows. */
#define OGLES2_CCT_PISTORM_STATE_ONLY       (OGLES2_CCT_PISTORM_MIN + 1)
/* ULONG: size of the window ogles2 opens itself when none of WINDOW, BITMAP
 * and MODEID is given (default 640 x 480); with MODEID, the screen size
 * (default: the mode's own). */
#define OGLES2_CCT_PISTORM_WIDTH            (OGLES2_CCT_PISTORM_MIN + 2)
#define OGLES2_CCT_PISTORM_HEIGHT           (OGLES2_CCT_PISTORM_MIN + 3)
/* struct Window **, output (aglCreateContext2, aglSetParams2): the window
 * that receives input -- the one ogles2 opened, the application's own, or,
 * fullscreen, the backdrop window on ogles2's screen (its WScreen is the
 * screen); NULL for an application bitmap. */
#define OGLES2_CCT_PISTORM_GET_WINDOW       (OGLES2_CCT_PISTORM_MIN + 4)
/* ULONG: samples per pixel of the default framebuffer, 0 (default) or 4:
 * 4x multisample antialiasing in the GPU's tile buffer, resolved as each
 * frame is stored (GL_SAMPLE_BUFFERS 1, GL_SAMPLES 4). Without the tag,
 * the environment variable OGLES2/MSAA (4 or 0) decides, so a program can
 * be given it from the Shell. Framebuffer objects are not multisampled. A
 * frame rendered in parts (glReadPixels, glFlush, glFinish, or a framebuffer
 * object drawn before its end) keeps its samples in GPU memory in between
 * (Pi 4), width x height x 16 bytes from the first such frame on; into its own bitmap
 * (OGLES2_CCT_BITMAP) a program draws between frames, after aglSwapBuffers,
 * not between such parts: the next part's samples replace that. */
#define OGLES2_CCT_PISTORM_MSAA             (OGLES2_CCT_PISTORM_MIN + 5)
/* (OGLES2_CCT_PISTORM_MIN + 6 is ogles3.library's ES_VERSION: not used here.) */
/* ULONG (aglCreateContext2, aglSetParams2): what aglSwapBuffers leaves in
 * the default framebuffer's colour, as EGL_SWAP_BEHAVIOR does for
 * eglSwapBuffers (EGL's values, so a port can pass its EGL constants; the
 * same tag and values as ogles3.library's): OGLES2_SWAP_DESTROYED, the
 * colour undefined (the next frame's first GPU job does not read the old
 * picture back into the GPU: a program that does not clear each frame saves
 * that read, 1.2 MB a frame at 640x480), or OGLES2_SWAP_PRESERVED, the
 * picture kept for the next frame (a program that draws only part of the
 * screen each frame over the last one). Without the tag, the environment
 * variable OGLES2/SwapPreserve (1 or 0) decides, else destroyed, but
 * preserved with OGLES2_CCT_BITMAP (the program may draw into its bitmap
 * between frames). Depth and stencil are always undefined after a swap.
 * Libraries up to 1.4-beta3 ignore the tag (and preserve). Any other
 * value fails aglCreateContext2 with OGLES2_CCE_BAD_TAGS. */
#define OGLES2_CCT_PISTORM_SWAP_BEHAVIOR    (OGLES2_CCT_PISTORM_MIN + 7)
#define OGLES2_SWAP_PRESERVED               0x3094 /* EGL_BUFFER_PRESERVED */
#define OGLES2_SWAP_DESTROYED               0x3095 /* EGL_BUFFER_DESTROYED */
/* ULONG (aglCreateContext2 only): screen buffers on a screen ogles2 opens
 * itself (OGLES2_CCT_MODEID), or for a window that is all of its private
 * screen (SDL2's full screen: a borderless window at 0,0 of the screen's
 * size, on a screen that is not public; the program must destroy the
 * context before it closes the screen): 1 (the default) renders into the
 * screen's own bitmap, as before; 2 or 3 render into a hidden buffer that
 * ChangeScreenBuffer shows at the display's refresh, so the picture never
 * tears and the frame rate is at most the refresh rate (OGLES2_CCT_VSYNC
 * makes no difference then). Measured with VideoCore.card 2.0 (its vertical
 * blank interrupt; older cards busy-wait each flip) on the Pi 4: both reach
 * the refresh rate, but with 2 a picture that takes the GPU longer than a
 * refresh halves it. Each buffer is a screen-sized bitmap (8 MB at
 * 1920x1080). Without the tag, the environment variable OGLES2/Buffers
 * (1, 2, 3, or auto: 1, then 3 once one would tear) decides.
 * Ignored, with a line in the log, in any other window, an application's
 * bitmap or when the buffers cannot be had (one buffer then). Any other
 * value fails aglCreateContext2 with OGLES2_CCE_BAD_TAGS. Libraries before
 * 1.5 ignore the tag. */
#define OGLES2_CCT_PISTORM_BUFFERS          (OGLES2_CCT_PISTORM_MIN + 8)
/* (OGLES2_CCT_PISTORM_MIN + 9 is ogles3.library's SHARE_ONE_TASK: not used here.) */
/* ULONG, a texture's name (aglSetParams2 only): the texture is copied into
 * the GPU's memory and layout now. The library otherwise does that at the
 * first draw that samples the texture (up to a few milliseconds for a large
 * one with all its levels); a program that loads textures ahead can spread
 * that over quiet frames, one tag a texture (several in a list are fine).
 * Give it after the texture's last level: a level added later has the copy
 * made again at the next draw. A texture that has its copy, or no complete
 * level 0 yet (a cube map: six faces), is left as it is. GL_OUT_OF_MEMORY
 * when there is no memory for the copy; no other GL error (a line in the
 * log for a name that is no texture). Bindings do not change. Libraries
 * up to 1.5-beta3 ignore the tag (a line in the log for each). */
#define OGLES2_CCT_PISTORM_PREPARE_TEXTURE  (OGLES2_CCT_PISTORM_MIN + 10)
/* ULONG, the type of the indices a mesh is drawn with (GL_UNSIGNED_BYTE,
 * GL_UNSIGNED_SHORT or GL_UNSIGNED_INT; 0: glDrawArrays, no indices;
 * aglSetParams2 only): the buffers the enabled vertex arrays read are
 * converted for the GPU now. The library otherwise does that at the first
 * draw from them (up to half a millisecond for 16,000 vertices of three
 * arrays). Give it with the mesh's arrays set and enabled, its element
 * buffer bound and the buffers filled; a tag a mesh. What is converted: the
 * whole of each GL_STATIC_DRAW buffer an enabled array reads, once a layout,
 * and the element buffer (16-bit indices, which the GPU reads where they
 * lie). GL_DYNAMIC_DRAW and GL_STREAM_DRAW buffers have nothing to prepare.
 * After a later glBufferSubData only what changed is converted again, after
 * glBufferData all of it. GL_OUT_OF_MEMORY when there is no memory for it; no
 * other GL error (a line in the log for a value that is no index type).
 * Libraries up to 1.5-beta3 ignore the tag (a line in the log for each). */
#define OGLES2_CCT_PISTORM_PREPARE_VERTEX_ARRAY (OGLES2_CCT_PISTORM_MIN + 11)

/* Error codes written to aglCreateContext2's *errcode. */
#define OGLES2_CCE_OK              0
#define OGLES2_CCE_NOMEM           1  /* out of memory */
#define OGLES2_CCE_NO_GPU          2  /* V3D not found or not usable */
#define OGLES2_CCE_BAD_TAGS        3  /* contradictory or invalid tags */
#define OGLES2_CCE_NO_DISPLAY      4  /* window, screen or bitmap unusable */
#define OGLES2_CCE_UNSUPPORTED     5  /* a requested feature is not supported */
#define OGLES2_CCE_NOT_IMPLEMENTED 6  /* development builds: entry not written yet */

/* Enums of the extensions ogles2 offers that <GLES2/gl2ext.h> lacks, with
 * the names AmigaOS 4's ogles2.library uses (desktop GL's, no suffix). */
#ifndef GL_TEXTURE_LOD_BIAS
#define GL_TEXTURE_LOD_BIAS           0x8501 /* EXT_texture_lod_bias: a texture parameter */
#define GL_MAX_TEXTURE_LOD_BIAS       0x84FD
#endif
#ifndef GL_TEXTURE_MIN_LOD
#define GL_TEXTURE_MIN_LOD            0x813A /* SGIS_texture_lod */
#define GL_TEXTURE_MAX_LOD            0x813B
#define GL_TEXTURE_BASE_LEVEL         0x813C
#define GL_TEXTURE_MAX_LEVEL          0x813D
#endif
#ifndef GL_MIRROR_CLAMP_TO_EDGE
#define GL_MIRROR_CLAMP_TO_EDGE       0x8743 /* ARB_texture_mirror_clamp_to_edge */
#endif
#ifndef GL_TEXTURE_RECTANGLE
#define GL_TEXTURE_RECTANGLE          0x84F5 /* ARB_texture_rectangle */
#define GL_TEXTURE_BINDING_RECTANGLE  0x84F6
#define GL_PROXY_TEXTURE_RECTANGLE    0x84F7
#define GL_MAX_RECTANGLE_TEXTURE_SIZE 0x84F8
#define GL_SAMPLER_2D_RECT            0x8B63
#endif
#ifndef GL_POLYGON_MODE
#define GL_POLYGON_MODE               0x0B40 /* glPolygonMode (AmigaOS 4) */
#define GL_POINT                      0x1B00
#define GL_LINE                       0x1B01
#define GL_FILL                       0x1B02
#endif
#ifndef GL_PROVOKING_VERTEX
#define GL_QUADS_FOLLOW_PROVOKING_VERTEX_CONVENTION 0x8E4C /* glProvokingVertex (AmigaOS 4) */
#define GL_FIRST_VERTEX_CONVENTION    0x8E4D
#define GL_LAST_VERTEX_CONVENTION     0x8E4E
#define GL_PROVOKING_VERTEX           0x8E4F
#endif
/* OES_get_program_binary: the one binary format, a .v3dp file (v3dp/FORMAT.md). */
#define GL_PROGRAM_BINARY_V3DP_PISTORM 0x56334450 /* "V3DP" */

extern struct Library *OGLES2Base;

#ifdef __cplusplus
}
#endif

#endif
