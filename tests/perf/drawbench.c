/*
 * drawbench: the CPU cost of the GL calls a game makes, call by call and as
 * one frame of Quake III's renderergl2 (71 draws a frame, 250 attribute
 * pointers, 180 buffer updates, ...). From ogles3's tests/perf (PI3_PLAN
 * 11.3, step 0). It draws into a small hidden bitmap: the GPU's work is
 * negligible, the times are the library's.
 *   usage: drawbench [MS=800] [TEST=name]
 * TEST: that test alone (for a profile). Each test runs about MS
 * milliseconds; a line per test:
 *   TEST ogles2 <name> <ns a call> ns (<calls>)
 * and the frame mix as fps of the mix alone (integers: clib2's printf
 * prints no floating point without its maths library).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <exec/types.h>
#include <devices/timer.h>
#include <graphics/gfx.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/timer.h>

#include <proto/ogles2.h>
#define LIB "ogles2"

#define W 128
#define H 128
#define NV 40       /* vertices a draw (Quake's: about 930 bytes of them) */
#define NI 160      /* indices a draw */
#define VSTRIDE 24  /* position 3 floats, texture coordinates 2, colour 4 bytes */

struct GfxBase *GfxBase;
struct Device *TimerBase;
static struct timerequest tr;
static ULONG efreq;

static double now_us(void)
{
    struct EClockVal e;
    ReadEClock(&e);
    return ((double)e.ev_hi * 4294967296.0 + (double)e.ev_lo) * 1e6 / (double)efreq;
}

static const char *vs_src =
    "attribute vec3 a_pos; attribute vec2 a_tc; attribute vec4 a_col;\n"
    "uniform mat4 u_mvp; varying vec2 v_tc; varying vec4 v_col;\n"
    "void main() { v_tc = a_tc; v_col = a_col; gl_Position = u_mvp * vec4(a_pos, 1.0); }\n";
static const char *fs_src[3] = {
    "precision mediump float; uniform sampler2D u_tex; uniform vec4 u_color; varying vec2 v_tc; varying vec4 v_col;\n"
    "void main() { gl_FragColor = texture2D(u_tex, v_tc) * v_col * u_color; }\n",
    "precision mediump float; uniform sampler2D u_tex; uniform vec4 u_color; varying vec2 v_tc; varying vec4 v_col;\n"
    "void main() { vec4 c = texture2D(u_tex, v_tc) * v_col; if (c.a < 0.5) discard; gl_FragColor = c * u_color; }\n",
    "precision mediump float; uniform sampler2D u_tex; uniform sampler2D u_light; uniform vec4 u_color;\n"
    "varying vec2 v_tc; varying vec4 v_col;\n"
    "void main() { gl_FragColor = texture2D(u_tex, v_tc) * texture2D(u_light, v_tc.yx) * u_color; }\n"};

static GLuint prog[3];
static GLint u_mvp[3], u_color[3];
static GLuint tex[4], vbo, ibo, svbo, sibo; /* svbo, sibo: GL_STATIC_DRAW, made once */
#define MESHES 64   /* draw_static_meshes: more than a job's index copies kept (draw.c's 16) */
#define SCENE 400   /* scene_*: a game port's frame: as many meshes, each drawn once a frame */
#define SCENE_NI(k) (60 + ((k) & 7) * 60) /* their indices: 60 to 480, 270 on average */
static GLuint mvbo, mibo; /* MESHES meshes, each NV vertices and NI indices, GL_STATIC_DRAW */
static UBYTE vdata[NV * VSTRIDE];
static UWORD idata[NI];
static float mvp[16];

static GLuint link(const char *fs)
{
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p;
    GLint ok = 0;
    glShaderSource(v, 1, &vs_src, 0);
    glShaderSource(f, 1, &fs, 0);
    glCompileShader(v);
    glCompileShader(f);
    p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "a_pos");
    glBindAttribLocation(p, 1, "a_tc");
    glBindAttribLocation(p, 2, "a_col");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

static void setup(void)
{
    static ULONG texels[64 * 64];
    int k, i;
    for (k = 0; k < 3; k++) {
        GLint s;
        glUseProgram(prog[k]);
        u_mvp[k] = glGetUniformLocation(prog[k], "u_mvp");
        u_color[k] = glGetUniformLocation(prog[k], "u_color");
        if ((s = glGetUniformLocation(prog[k], "u_tex")) >= 0)
            glUniform1i(s, 0);
        if ((s = glGetUniformLocation(prog[k], "u_light")) >= 0)
            glUniform1i(s, 1);
        glUniform4f(u_color[k], 1, 1, 1, 1);
    }
    glGenTextures(4, tex);
    for (k = 0; k < 4; k++) {
        for (i = 0; i < 64 * 64; i++)
            texels[i] = 0xff000000UL | ((ULONG)(i * (k + 3)) & 0xffffff);
        glBindTexture(GL_TEXTURE_2D, tex[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, tex[3]);
    glActiveTexture(GL_TEXTURE0);
    /* A small fan of triangles in the middle of the picture: few pixels */
    for (i = 0; i < NV; i++) {
        float *p = (float *)(vdata + i * VSTRIDE);
        p[0] = (float)(i % 8) * 0.02f - 0.08f;
        p[1] = (float)(i / 8) * 0.02f - 0.05f;
        p[2] = 0.0f;
        p[3] = (float)(i % 8) / 8.0f;
        p[4] = (float)(i / 8) / 5.0f;
        vdata[i * VSTRIDE + 20] = vdata[i * VSTRIDE + 21] = vdata[i * VSTRIDE + 22] = vdata[i * VSTRIDE + 23] = 255;
    }
    for (i = 0; i < NI; i++)
        idata[i] = (UWORD)((i / 3 + i % 3) % NV);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ibo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, 16 * NV * VSTRIDE, 0, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, 16 * NI * 2, 0, GL_DYNAMIC_DRAW);
    for (k = 0; k < 16; k++) {
        glBufferSubData(GL_ARRAY_BUFFER, k * NV * VSTRIDE, NV * VSTRIDE, vdata);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, k * NI * 2, NI * 2, idata);
    }
    /* A model's way: vertices and indices given once (GL_STATIC_DRAW) */
    glGenBuffers(1, &svbo);
    glGenBuffers(1, &sibo);
    glBindBuffer(GL_ARRAY_BUFFER, svbo);
    glBufferData(GL_ARRAY_BUFFER, NV * VSTRIDE, vdata, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, NI * 2, idata, GL_STATIC_DRAW);
    /* A scene's way: many models in one buffer, each drawn once a frame */
    glGenBuffers(1, &mvbo);
    glGenBuffers(1, &mibo);
    glBindBuffer(GL_ARRAY_BUFFER, mvbo);
    glBufferData(GL_ARRAY_BUFFER, MESHES * NV * VSTRIDE, 0, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, MESHES * NI * 2, 0, GL_STATIC_DRAW);
    for (k = 0; k < MESHES; k++) {
        static UWORD mi[NI];
        glBufferSubData(GL_ARRAY_BUFFER, k * NV * VSTRIDE, NV * VSTRIDE, vdata);
        for (i = 0; i < NI; i++)
            mi[i] = (UWORD)(idata[i] + k * NV);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, k * NI * 2, NI * 2, mi);
    }
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    for (k = 0; k < 3; k++)
        glEnableVertexAttribArray(k);
    memset(mvp, 0, sizeof(mvp));
    mvp[0] = mvp[5] = mvp[10] = mvp[15] = 1.0f;
    glViewport(0, 0, W, H);
    glEnable(GL_DEPTH_TEST);
    glUseProgram(prog[0]);
    glUniformMatrix4fv(u_mvp[0], 1, GL_FALSE, mvp);
}

static void pointers(int slice)
{
    ULONG o = (ULONG)slice * NV * VSTRIDE;
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, VSTRIDE, (void *)o);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, VSTRIDE, (void *)(o + 12));
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, VSTRIDE, (void *)(o + 20));
}

/* ---- the tests: each does `n` of its calls; FALSE: not one at all */
typedef void (*test_fn)(int n);

static void t_vap(int n)
{
    int i;
    for (i = 0; i < n; i++)
        glVertexAttribPointer(i % 3, 3, GL_FLOAT, GL_FALSE, VSTRIDE, (void *)(ULONG)((i & 15) * 4));
}
static void t_enable(int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (i & 1)
            glDisable(GL_BLEND);
        else
            glEnable(GL_BLEND);
}
static void t_bindbuf(int n)
{
    int i;
    for (i = 0; i < n; i++)
        glBindBuffer(GL_ARRAY_BUFFER, (i & 1) ? vbo : ibo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
}
static void t_bindtex(int n)
{
    int i;
    for (i = 0; i < n; i++)
        glBindTexture(GL_TEXTURE_2D, tex[i & 3]);
}
static void t_useprog(int n)
{
    int i;
    for (i = 0; i < n; i++)
        glUseProgram(prog[i % 3]);
    glUseProgram(prog[0]);
}
static void t_uniform4f(int n)
{
    int i;
    for (i = 0; i < n; i++)
        glUniform4f(u_color[0], 1.0f, (float)(i & 1), 1.0f, 1.0f);
}
static void t_matrix(int n)
{
    int i;
    for (i = 0; i < n; i++) {
        mvp[12] = (float)(i & 7) * 0.001f;
        glUniformMatrix4fv(u_mvp[0], 1, GL_FALSE, mvp);
    }
}
static void t_subdata(int n)
{
    int i;
    for (i = 0; i < n; i++)
        glBufferSubData(GL_ARRAY_BUFFER, (i & 15) * NV * VSTRIDE, NV * VSTRIDE, vdata);
}
static void t_bufdata(int n)
{
    static GLuint b;
    int i;
    if (!b)
        glGenBuffers(1, &b);
    glBindBuffer(GL_ARRAY_BUFFER, b);
    for (i = 0; i < n; i++)
        glBufferData(GL_ARRAY_BUFFER, NV * VSTRIDE, vdata, GL_STREAM_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
}
/* The same draw again and again: the draw's own cost */
static void t_draw(int n)
{
    int i;
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    pointers(0);
    for (i = 0; i < n; i++)
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, 0);
}
/* Draws from static vertex and element buffers (a model's way) */
static void t_draw_static(int n)
{
    int i;
    glBindBuffer(GL_ARRAY_BUFFER, svbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sibo);
    pointers(0);
    for (i = 0; i < n; i++)
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, 0);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    pointers(0);
}
/* Draws of MESHES different static meshes in turn (a scene of models: few
 * of a job's draws repeat an earlier one's indices) */
static void t_draw_meshes(int n)
{
    int i;
    glBindBuffer(GL_ARRAY_BUFFER, mvbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mibo);
    pointers(0);
    for (i = 0; i < n; i++)
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, (void *)((ULONG)(i % MESHES) * NI * 2));
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    pointers(0);
}
/* Draws from client arrays (gl4es's way, Quake III through it) */
static void t_draw_client(int n)
{
    int i;
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, VSTRIDE, vdata);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, VSTRIDE, vdata + 12);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, VSTRIDE, vdata + 20);
    for (i = 0; i < n; i++)
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, idata);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
}
/* The same draw with one thing changed before each: blending (every draw
 * sends the whole state again), the program, the texture. */
static void t_draw_blend(int n)
{
    int i;
    t_draw(0);
    for (i = 0; i < n; i++) {
        if (i & 1)
            glDisable(GL_BLEND);
        else
            glEnable(GL_BLEND);
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, 0);
    }
    glDisable(GL_BLEND);
}
/* A depth clear after a draw of the frame (drawn as a rectangle, as Quake
 * III's view clears): a call is the clear and the draw before it. */
static void t_clear_mid(int n)
{
    int i;
    t_draw(0);
    for (i = 0; i < n; i++) {
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, 0);
        glClear(GL_DEPTH_BUFFER_BIT);
    }
}
/* As Quake III's GL_State between draws: the blend function (blending on)
 * and the depth function */
static void t_draw_blendfunc(int n)
{
    int i;
    t_draw(0);
    glEnable(GL_BLEND);
    for (i = 0; i < n; i++) {
        if (i & 1)
            glBlendFunc(GL_ONE, GL_ONE);
        else
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, 0);
    }
    glDisable(GL_BLEND);
}
static void t_draw_depthfunc(int n)
{
    int i;
    t_draw(0);
    for (i = 0; i < n; i++) {
        glDepthFunc((i & 1) ? GL_LEQUAL : GL_EQUAL);
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, 0);
    }
    glDepthFunc(GL_LESS);
}
static void t_draw_prog(int n)
{
    int i;
    t_draw(0);
    for (i = 0; i < n; i++) {
        glUseProgram(prog[i & 1]);
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, 0);
    }
    glUseProgram(prog[0]);
}
static void t_draw_tex(int n)
{
    int i;
    t_draw(0);
    for (i = 0; i < n; i++) {
        glBindTexture(GL_TEXTURE_2D, tex[i & 3]);
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, 0);
    }
}
/* A draw after a new matrix and new pointers into another part of the
 * buffer (the state changes every draw of a game makes) */
static void t_draw_state(int n)
{
    int i;
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    for (i = 0; i < n; i++) {
        mvp[12] = (float)(i & 7) * 0.001f;
        glUniformMatrix4fv(u_mvp[0], 1, GL_FALSE, mvp);
        pointers(i & 15);
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, (void *)(ULONG)((i & 15) * NI * 2));
    }
}
/* One frame of Quake III's renderergl2 by its counts: per draw a program
 * now and then, a texture, uniforms, the vertices and indices streamed into
 * the buffers, three pointers, blending toggled, the draw. n: draws. */
static void t_mix(int n)
{
    int i;
    for (i = 0; i < n; i++) {
        int k = (i / 3) % 3, s = i & 15;
        if (i % 3 == 0) {
            glUseProgram(prog[k]);
            glUniformMatrix4fv(u_mvp[k], 1, GL_FALSE, mvp);
        }
        glBindTexture(GL_TEXTURE_2D, tex[i & 3]);
        glUniform4f(u_color[k], 1.0f, 1.0f, 1.0f, (i & 1) ? 1.0f : 0.5f);
        if (i & 1)
            glUniformMatrix4fv(u_mvp[k], 1, GL_FALSE, mvp);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferSubData(GL_ARRAY_BUFFER, s * NV * VSTRIDE, NV * VSTRIDE, vdata);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, s * NI * 2, NI * 2, idata);
        pointers(s);
        if (i % 4 == 0)
            glEnable(GL_BLEND);
        else if (i % 4 == 2)
            glDisable(GL_BLEND);
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, (void *)(ULONG)(s * NI * 2));
    }
}


/* A game port's frame by its counts (a report on ogles3, 2026-12-16: 385
 * draws and 429 program or uniform changes a frame): SCENE static meshes of
 * different sizes in one vertex and one index buffer, each drawn once a
 * frame (a round) after its own buffer binds and pointers. */
static GLuint scvbo, scibo;
static ULONG scoff[SCENE];
static void scene_setup(void)
{
    static UWORD mi[SCENE_NI(7)];
    ULONG o = 0;
    int k, i;
    if (scvbo)
        return;
    for (k = 0; k < SCENE; k++) {
        scoff[k] = o;
        o += SCENE_NI(k) * 2;
    }
    glGenBuffers(1, &scvbo);
    glGenBuffers(1, &scibo);
    glBindBuffer(GL_ARRAY_BUFFER, scvbo);
    glBufferData(GL_ARRAY_BUFFER, SCENE * NV * VSTRIDE, 0, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, scibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, o, 0, GL_STATIC_DRAW);
    for (k = 0; k < SCENE; k++) {
        glBufferSubData(GL_ARRAY_BUFFER, k * NV * VSTRIDE, NV * VSTRIDE, vdata);
        for (i = 0; i < SCENE_NI(k); i++)
            mi[i] = (UWORD)((i / 3 + i % 3) % NV + k * NV);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, scoff[k], SCENE_NI(k) * 2, mi);
    }
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
}
static void scene(int n, int update)
{
    static const UWORD three[4] = {0, 1, 2, 0};
    int i;
    for (i = 0; i < n; i++) {
        int k = i % SCENE;
        glBindBuffer(GL_ARRAY_BUFFER, scvbo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, scibo);
        pointers(0); /* the indices hold the mesh's place */
        /* 8 bytes of a mesh drawn later in the frame: their values' own */
        if (update && !(i % update)) {
            int m = (k + 37) % SCENE, j;
            UWORD w[4];
            for (j = 0; j < 4; j++)
                w[j] = (UWORD)((j / 3 + three[j]) % NV + m * NV);
            glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, scoff[m], 8, w);
        }
        glUniform4f(u_color[0], 1.0f, 1.0f, 1.0f, (k & 1) ? 1.0f : 0.5f);
        glDrawElements(GL_TRIANGLES, SCENE_NI(k), GL_UNSIGNED_SHORT, (void *)scoff[k]);
    }
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    pointers(0);
}
static void t_scene(int n)
{
    scene_setup();
    scene(n, 0);
}
/* with a small index update before every 8th draw */
static void t_scene_upd(int n)
{
    scene_setup();
    scene(n, 8);
}

/* A game's lit draw: a vertex shader with a matrix, a normal matrix and
 * four lights (about 50 uniform words, constants between them), its matrix
 * changed before each draw, so both vertex streams (coordinate and vertex
 * shader) are written again each draw (docs/GLES3_PLAN.md: the uniform
 * stream's cost a word). */
static const char *lit_vs =
    "attribute vec3 a_pos; attribute vec2 a_tc; attribute vec4 a_col;\n"
    "uniform mat4 u_mvp; uniform mat3 u_nm; uniform vec3 u_ldir[4]; uniform vec3 u_lcol[4]; uniform vec4 u_amb;\n"
    "varying vec4 v_col;\n"
    "void main() {\n"
    "  vec3 n = normalize(u_nm * vec3(a_tc, 1.0)); vec3 c = u_amb.rgb;\n"
    "  for (int i = 0; i < 4; i++) c += u_lcol[i] * max(dot(n, u_ldir[i]), 0.0);\n"
    "  v_col = vec4(c, 1.0) * a_col; gl_Position = u_mvp * vec4(a_pos, 1.0); }\n";
static const char *lit_fs = "precision mediump float; varying vec4 v_col; void main() { gl_FragColor = v_col; }\n";
static GLuint lit_prog;
static GLint lit_mvp;
static BOOL lit_setup(void)
{
    static const GLfloat nm[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    static const GLfloat dir[12] = {0, 0, 1, 0, 1, 0, 1, 0, 0, 0.6f, 0.8f, 0};
    static const GLfloat col[12] = {0.5f, 0.5f, 0.5f, 0.2f, 0.3f, 0.4f, 0.1f, 0.1f, 0.1f, 0.3f, 0.2f, 0.1f};
    GLuint v, f;
    GLint ok = 0;
    if (lit_prog)
        return TRUE;
    v = glCreateShader(GL_VERTEX_SHADER);
    f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &lit_vs, 0);
    glShaderSource(f, 1, &lit_fs, 0);
    glCompileShader(v);
    glCompileShader(f);
    lit_prog = glCreateProgram();
    glAttachShader(lit_prog, v);
    glAttachShader(lit_prog, f);
    glBindAttribLocation(lit_prog, 0, "a_pos");
    glBindAttribLocation(lit_prog, 1, "a_tc");
    glBindAttribLocation(lit_prog, 2, "a_col");
    glLinkProgram(lit_prog);
    glDeleteShader(v);
    glDeleteShader(f);
    glGetProgramiv(lit_prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(lit_prog);
        lit_prog = 0;
        return FALSE;
    }
    glUseProgram(lit_prog);
    lit_mvp = glGetUniformLocation(lit_prog, "u_mvp");
    glUniformMatrix3fv(glGetUniformLocation(lit_prog, "u_nm"), 1, GL_FALSE, nm);
    glUniform3fv(glGetUniformLocation(lit_prog, "u_ldir"), 4, dir);
    glUniform3fv(glGetUniformLocation(lit_prog, "u_lcol"), 4, col);
    glUniform4f(glGetUniformLocation(lit_prog, "u_amb"), 0.2f, 0.2f, 0.2f, 1.0f);
    glUseProgram(prog[0]);
    return TRUE;
}
static void t_lit(int n)
{
    int i;
    glUseProgram(lit_prog);
    t_draw(0);
    for (i = 0; i < n; i++) {
        mvp[12] = (float)(i & 7) * 0.001f;
        glUniformMatrix4fv(lit_mvp, 1, GL_FALSE, mvp);
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, 0);
    }
    mvp[12] = 0.0f;
    glUseProgram(prog[0]);
}

/* The same draws into a framebuffer object (a 128x128 colour texture and a
 * 16-bit depth renderbuffer, a game's render target): what a draw into an
 * object costs beyond one into the default framebuffer (a game port's
 * report, 2026-12-21). The binding back to 0 is in the time: once a round. */
static GLuint fbo, fbo_tex, fbo_depth;
static BOOL fbo_setup(void)
{
    if (fbo)
        return TRUE;
    glGenTextures(1, &fbo_tex);
    glBindTexture(GL_TEXTURE_2D, fbo_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glGenRenderbuffers(1, &fbo_depth);
    glBindRenderbuffer(GL_RENDERBUFFER, fbo_depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, W, H);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbo_tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, fbo_depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return FALSE;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return TRUE;
}
static void t_fbo_draw(int n)
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    t_draw(n);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
static void t_fbo_scene(int n)
{
    scene_setup();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    scene(n, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}


/* Runs a test in rounds of `per` calls, a swap after each round (outside the
 * time), for about ms milliseconds; the time a call. */
static double run(test_fn f, int per, int ms, ULONG *calls)
{
    double t = 0.0, start = now_us();
    ULONG c = 0;
    f(per); /* once untimed: the first draws compile and load */
    aglSwapBuffers();
    while (now_us() - start < ms * 1000.0) {
        double t0 = now_us();
        f(per);
        t += now_us() - t0;
        c += per;
        aglSwapBuffers();
    }
    glFinish();
    *calls = c;
    return c ? t / c : 0.0;
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        test_fn f;
        int per;
    } tests[] = {
        {"glVertexAttribPointer", t_vap, 500},
        {"glEnable/glDisable", t_enable, 500},
        {"glBindBuffer", t_bindbuf, 500},
        {"glBindTexture", t_bindtex, 500},
        {"glUseProgram", t_useprog, 300},
        {"glUniform4f", t_uniform4f, 500},
        {"glUniformMatrix4fv", t_matrix, 500},
        {"glBufferSubData_960B", t_subdata, 200},
        {"glBufferData_960B", t_bufdata, 200},
        {"draw_same", t_draw, 100},
        {"draw_static_indexed", t_draw_static, 100},
        {"draw_static_meshes", t_draw_meshes, 100},
        {"draw_client_arrays", t_draw_client, 100},
        {"draw_blend_toggled", t_draw_blend, 100},
        {"draw_then_depth_clear", t_clear_mid, 20},
        {"draw_blendfunc_switched", t_draw_blendfunc, 100},
        {"draw_depthfunc_switched", t_draw_depthfunc, 100},
        {"draw_program_switched", t_draw_prog, 100},
        {"draw_texture_switched", t_draw_tex, 100},
        {"draw_matrix_pointers", t_draw_state, 100},
        {"draw_lit_matrix", t_lit, 100},
        {"scene_draw", t_scene, SCENE},
        {"scene_index_updates", t_scene_upd, SCENE},
        {"fbo_draw_same", t_fbo_draw, 100},
        {"fbo_scene_draw", t_fbo_scene, SCENE},
        {"frame_mix_per_draw", t_mix, 71},
    };
    struct BitMap *bm = 0;
    void *ctx = 0;
    ULONG err = 0, calls;
    int ms = 800, k, i, ok = 0;
    const char *only = 0;
    double sum = 0.0;

    for (i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "MS=", 3))
            ms = atoi(argv[i] + 3);
        else if (!strncmp(argv[i], "TEST=", 5))
            only = strcmp(argv[i] + 5, "all") ? argv[i] + 5 : 0;
    }
    if (OpenDevice((STRPTR)TIMERNAME, UNIT_ECLOCK, (struct IORequest *)&tr, 0)) {
        printf("no timer.device\n");
        return 20;
    }
    TimerBase = tr.tr_node.io_Device;
    {
        struct EClockVal e;
        efreq = ReadEClock(&e);
    }
    GfxBase = (struct GfxBase *)OpenLibrary((STRPTR) "graphics.library", 39);
    if (GfxBase)
        bm = AllocBitMap(W, H, 32, BMF_MINPLANES | BMF_SPECIALFMT | SHIFT_PIXFMT(PIXFMT_BGRA32), 0);
    if (!bm || !OGLES2Open()) {
        printf("needs a 32-bit bitmap and %s.library\n", LIB);
        goto out;
    }
    ctx = aglCreateContextTags2(&err, OGLES2_CCT_BITMAP, (ULONG)bm, OGLES2_CCT_DEPTH, 24, OGLES2_CCT_VSYNC, FALSE,
                                TAG_DONE);
    if (!ctx) {
        printf("aglCreateContext2 failed (%lu)\n", (unsigned long)err);
        goto out;
    }
    aglMakeCurrent(ctx);
    for (k = 0; k < 3; k++)
        if (!(prog[k] = link(fs_src[k]))) {
            printf("program %d does not link\n", k);
            goto out;
        }
    setup();
    printf("drawbench %s, %d ms a test; %s", (const char *)glGetString(GL_VERSION), ms,
           (const char *)OGLES2Base->lib_IdString);
    for (k = 0; k < (int)(sizeof(tests) / sizeof(tests[0])); k++) {
        double us;
        if (only && strcmp(only, tests[k].name))
            continue;
        if (tests[k].f == t_lit && !lit_setup()) {
            printf("TEST %s %-24s does not link\n", LIB, tests[k].name);
            continue;
        }
        if ((tests[k].f == t_fbo_draw || tests[k].f == t_fbo_scene) && !fbo_setup()) {
            printf("TEST %s %-24s incomplete framebuffer\n", LIB, tests[k].name);
            continue;
        }
        us = run(tests[k].f, tests[k].per, ms, &calls);
        printf("TEST %s %-24s %8lu ns (%lu)\n", LIB, tests[k].name, (unsigned long)(us * 1000.0 + 0.5),
               (unsigned long)calls);
        if (tests[k].f == t_mix && us > 0.0)
            printf("TEST %s %-24s %8lu fps of 71-draw frames (the calls alone)\n", LIB, "frame_mix",
                   (unsigned long)(1e6 / (us * 71) + 0.5));
        sum += us;
    }
    ok = glGetError() == GL_NO_ERROR;
    printf("TEST %s %-24s %s\n", LIB, "gl_error", ok ? "none" : "SET");
out:
    if (ctx)
        aglDestroyContext(ctx);
    OGLES2Close();
    if (bm)
        FreeBitMap(bm);
    if (GfxBase)
        CloseLibrary((struct Library *)GfxBase);
    if (TimerBase)
        CloseDevice((struct IORequest *)&tr);
    return ok ? 0 : 10;
}
