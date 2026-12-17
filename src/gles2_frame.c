// libgles2frame - the offscreen frame of the GLES 1 shim, for GLES 2 titles.
//
// A GL title draws into the drawable it is given at the size of the mode it
// asked for, from the bottom left. The GLES 1 shim (gles_oes_shim.c) gives such
// a title a framebuffer of exactly that size as its framebuffer 0 and draws it
// onto the card at one scale before every swap. A GLES 2 title never loads that
// library: Asphalt 6 drew its 1024x768 into one corner of the BraX3's card, and
// Thermal Pad its 320x480 into a small box at the bottom left.
//
// pdk-run preloads this library into every title, so that its glBindFramebuffer
// and glGetIntegerv come before libGLESv2's. It does nothing until the SDL shim
// calls pdk_gl2_begin after a GL mode-set that the GLES 1 shim did not take.
//
// It also decodes the compressed textures the Palm GPUs took and Mesa does not,
// and names them in GL_EXTENSIONS, as the GLES 1 shim does for its titles:
// Asphalt 6 uploads its art as ATC, which Mesa refuses, and drew every surface
// in one flat colour. Built with hidden visibility: only what is marked EXPORT
// is seen outside, so its copy of texdecode never stands in for the GLES 1
// shim's.
//
// And it passes a title's shaders on with what the Palm compilers ignored and
// Mesa's refuses taken out (glsl_fixup.h).

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "glsl_fixup.h"
#include "present_geom.h"
#include "texdecode.h"

#define EXPORT __attribute__((visibility("default")))

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLboolean;
typedef float GLfloat;
typedef char GLchar;

#define GL_TEXTURE_2D                 0x0DE1
#define GL_TEXTURE0                   0x84C0
#define GL_ACTIVE_TEXTURE             0x84E0
#define GL_TEXTURE_BINDING_2D         0x8069
#define GL_TEXTURE_MIN_FILTER         0x2801
#define GL_TEXTURE_MAG_FILTER         0x2800
#define GL_TEXTURE_WRAP_S             0x2802
#define GL_TEXTURE_WRAP_T             0x2803
#define GL_LINEAR                     0x2601
#define GL_CLAMP_TO_EDGE              0x812F
#define GL_RGBA                       0x1908
#define GL_UNSIGNED_BYTE              0x1401
#define GL_FLOAT                      0x1406
#define GL_FRAMEBUFFER                0x8D40
#define GL_RENDERBUFFER               0x8D41
#define GL_FRAMEBUFFER_BINDING        0x8CA6
#define GL_READ_FRAMEBUFFER_BINDING   0x8CAA
#define GL_COLOR_ATTACHMENT0          0x8CE0
#define GL_DEPTH_ATTACHMENT           0x8D00
#define GL_STENCIL_ATTACHMENT         0x8D20
#define GL_FRAMEBUFFER_COMPLETE       0x8CD5
#define GL_DEPTH24_STENCIL8           0x88F0
#define GL_DEPTH_COMPONENT16          0x81A5
#define GL_COLOR_BUFFER_BIT           0x4000
#define GL_VIEWPORT                   0x0BA2
#define GL_COLOR_WRITEMASK            0x0C23
#define GL_COLOR_CLEAR_VALUE          0x0C22
#define GL_CURRENT_PROGRAM            0x8B8D
#define GL_ARRAY_BUFFER               0x8892
#define GL_ARRAY_BUFFER_BINDING       0x8894
#define GL_VERTEX_ARRAY_BINDING       0x85B5
#define GL_VERTEX_ATTRIB_ARRAY_ENABLED        0x8622
#define GL_VERTEX_ATTRIB_ARRAY_SIZE           0x8623
#define GL_VERTEX_ATTRIB_ARRAY_STRIDE         0x8624
#define GL_VERTEX_ATTRIB_ARRAY_TYPE           0x8625
#define GL_VERTEX_ATTRIB_ARRAY_NORMALIZED     0x886A
#define GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING 0x889F
#define GL_VERTEX_ATTRIB_ARRAY_POINTER        0x8645
#define GL_TRIANGLE_STRIP             0x0005
#define GL_VERTEX_SHADER              0x8B31
#define GL_FRAGMENT_SHADER            0x8B30
#define GL_COMPILE_STATUS             0x8B81
#define GL_LINK_STATUS                0x8B82
#define GL_EXTENSIONS                 0x1F03
#define GL_VERSION                    0x1F02
#define GL_UNPACK_ALIGNMENT           0x0CF5

static int verbose(void)
{
    static int v = -1;
    if (v < 0) v = getenv("PDK_GLES_DEBUG") ? 1 : 0;
    return v;
}

// The library's own entry point, looked up without loading it: SDL opens
// libEGL, and libGLESv2 for a title that never links it (one that draws into
// a software surface, whose frame the SDL shim keeps here), for itself, out of
// the global scope. Where it is found it stays loaded (RTLD_NODELETE), as the
// frame keeps what it found: SDL unloads its libGLESv2 when a title sets a
// new mode, and PCSX ReARMed, going from a software mode to a GLES 1 one,
// called glGetString into code no longer there.
static void *own(const char *lib_name, const char *name)
{
    void *p = NULL;
    void *lib = dlopen(lib_name, RTLD_LAZY | RTLD_NOLOAD | RTLD_NODELETE);
    if (lib) {
        p = dlsym(lib, name);
        dlclose(lib);    // the reference just taken; the library itself stays
    }
    return p;
}

// libGLESv2's (or libEGL's) own entry points, past this library's wrappers.
// Never RTLD_DEFAULT: that finds the wrappers below first. GL from libGLESv2
// itself where it is loaded, as past RTLD_NEXT there may be another library's
// wrappers of the same names: our libGLES_CM's, in a title that links both GL
// libraries and loads it first (apkenv), whose glViewport scaled the frame's
// own present to the title's mode, into a corner of the card. EGL past
// RTLD_NEXT, as before, then from libEGL.
static void *next(const char *name)
{
    const int egl = name[0] == 'e';
    void *p = egl ? NULL : own("libGLESv2.so.2", name);
    if (!p)
        p = dlsym(RTLD_NEXT, name);
    if (!p && egl)
        p = own("libEGL.so.1", name);
    if (!p && verbose())
        fprintf(stderr, "[gles2-frame] no %s\n", name);
    return p;
}
#define NEXT(var, name) do { if (!(var)) { void *s_ = next(name); memcpy(&(var), &s_, sizeof(var)); } } while (0)

static struct {
    void *(*cur_ctx)(void);
    void *(*cur_dpy)(void);
    void *(*cur_surf)(GLint);
    unsigned (*query_surf)(void *, void *, GLint, GLint *);
    void (*bind_fb)(GLenum, GLuint);
    void (*gen_fb)(GLsizei, GLuint *);
    GLboolean (*is_fb)(GLuint);
    void (*del_fb)(GLsizei, const GLuint *);
    void (*gen_rb)(GLsizei, GLuint *);
    GLboolean (*is_rb)(GLuint);
    void (*del_rb)(GLsizei, const GLuint *);
    void (*bind_rb)(GLenum, GLuint);
    void (*rb_storage)(GLenum, GLenum, GLsizei, GLsizei);
    void (*fb_rb)(GLenum, GLenum, GLenum, GLuint);
    void (*fb_tex)(GLenum, GLenum, GLenum, GLuint, GLint);
    GLenum (*status)(GLenum);
    void (*getiv)(GLenum, GLint *);
    void (*getfv)(GLenum, GLfloat *);
    const unsigned char *(*get_string)(GLenum);
    void (*viewport)(GLint, GLint, GLsizei, GLsizei);
    void (*clear)(unsigned);
    void (*clear_color)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*color_mask)(GLboolean, GLboolean, GLboolean, GLboolean);
    void (*enable)(GLenum);
    void (*disable)(GLenum);
    GLboolean (*is_enabled)(GLenum);
    void (*active_tex)(GLenum);
    void (*bind_tex)(GLenum, GLuint);
    void (*gen_tex)(GLsizei, GLuint *);
    GLboolean (*is_tex)(GLuint);
    void (*del_tex)(GLsizei, const GLuint *);
    void (*tex_image)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    void (*tex_parami)(GLenum, GLenum, GLint);
    void (*tex_sub_image)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
    void (*pixel_store)(GLenum, GLint);
    GLuint (*create_shader)(GLenum);
    void (*shader_source)(GLuint, GLsizei, const GLchar *const *, const GLint *);
    void (*compile)(GLuint);
    void (*get_shaderiv)(GLuint, GLenum, GLint *);
    void (*del_shader)(GLuint);
    GLuint (*create_program)(void);
    void (*attach)(GLuint, GLuint);
    void (*bind_attrib)(GLuint, GLuint, const GLchar *);
    void (*link)(GLuint);
    void (*get_programiv)(GLuint, GLenum, GLint *);
    void (*del_program)(GLuint);
    void (*use)(GLuint);
    void (*bind_buffer)(GLenum, GLuint);
    void (*attrib_ptr)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
    void (*enable_attrib)(GLuint);
    void (*disable_attrib)(GLuint);
    void (*get_attribiv)(GLuint, GLenum, GLint *);
    void (*get_attrib_ptr)(GLuint, GLenum, void **);
    void (*draw_arrays)(GLenum, GLint, GLsizei);
    void (*bind_vao)(GLuint);       // optional: OES_vertex_array_object or GLES 3
} gl;

static int load_gl(void)
{
    NEXT(gl.cur_ctx, "eglGetCurrentContext");
    NEXT(gl.cur_dpy, "eglGetCurrentDisplay");
    NEXT(gl.cur_surf, "eglGetCurrentSurface");
    NEXT(gl.query_surf, "eglQuerySurface");
    NEXT(gl.bind_fb, "glBindFramebuffer");
    NEXT(gl.gen_fb, "glGenFramebuffers");
    NEXT(gl.is_fb, "glIsFramebuffer");
    NEXT(gl.del_fb, "glDeleteFramebuffers");
    NEXT(gl.gen_rb, "glGenRenderbuffers");
    NEXT(gl.is_rb, "glIsRenderbuffer");
    NEXT(gl.del_rb, "glDeleteRenderbuffers");
    NEXT(gl.bind_rb, "glBindRenderbuffer");
    NEXT(gl.rb_storage, "glRenderbufferStorage");
    NEXT(gl.fb_rb, "glFramebufferRenderbuffer");
    NEXT(gl.fb_tex, "glFramebufferTexture2D");
    NEXT(gl.status, "glCheckFramebufferStatus");
    NEXT(gl.getiv, "glGetIntegerv");
    NEXT(gl.getfv, "glGetFloatv");
    NEXT(gl.get_string, "glGetString");
    NEXT(gl.viewport, "glViewport");
    NEXT(gl.clear, "glClear");
    NEXT(gl.clear_color, "glClearColor");
    NEXT(gl.color_mask, "glColorMask");
    NEXT(gl.enable, "glEnable");
    NEXT(gl.disable, "glDisable");
    NEXT(gl.is_enabled, "glIsEnabled");
    NEXT(gl.active_tex, "glActiveTexture");
    NEXT(gl.bind_tex, "glBindTexture");
    NEXT(gl.gen_tex, "glGenTextures");
    NEXT(gl.is_tex, "glIsTexture");
    NEXT(gl.del_tex, "glDeleteTextures");
    NEXT(gl.tex_image, "glTexImage2D");
    NEXT(gl.tex_parami, "glTexParameteri");
    NEXT(gl.tex_sub_image, "glTexSubImage2D");
    NEXT(gl.pixel_store, "glPixelStorei");
    NEXT(gl.create_shader, "glCreateShader");
    NEXT(gl.shader_source, "glShaderSource");
    NEXT(gl.compile, "glCompileShader");
    NEXT(gl.get_shaderiv, "glGetShaderiv");
    NEXT(gl.del_shader, "glDeleteShader");
    NEXT(gl.create_program, "glCreateProgram");
    NEXT(gl.attach, "glAttachShader");
    NEXT(gl.bind_attrib, "glBindAttribLocation");
    NEXT(gl.link, "glLinkProgram");
    NEXT(gl.get_programiv, "glGetProgramiv");
    NEXT(gl.del_program, "glDeleteProgram");
    NEXT(gl.use, "glUseProgram");
    NEXT(gl.bind_buffer, "glBindBuffer");
    NEXT(gl.attrib_ptr, "glVertexAttribPointer");
    NEXT(gl.enable_attrib, "glEnableVertexAttribArray");
    NEXT(gl.disable_attrib, "glDisableVertexAttribArray");
    NEXT(gl.get_attribiv, "glGetVertexAttribiv");
    NEXT(gl.get_attrib_ptr, "glGetVertexAttribPointerv");
    NEXT(gl.draw_arrays, "glDrawArrays");
    return gl.cur_ctx && gl.cur_dpy && gl.cur_surf && gl.query_surf && gl.bind_fb && gl.gen_fb &&
           gl.del_fb && gl.gen_rb && gl.del_rb && gl.bind_rb && gl.rb_storage && gl.fb_rb &&
           gl.fb_tex && gl.status && gl.getiv && gl.getfv && gl.get_string && gl.viewport &&
           gl.clear && gl.clear_color && gl.color_mask && gl.enable && gl.disable &&
           gl.is_enabled && gl.active_tex && gl.bind_tex && gl.gen_tex && gl.del_tex &&
           gl.tex_image && gl.tex_parami && gl.tex_sub_image && gl.pixel_store && gl.create_shader && gl.shader_source && gl.compile &&
           gl.get_shaderiv && gl.del_shader && gl.create_program && gl.attach && gl.bind_attrib &&
           gl.link && gl.get_programiv && gl.del_program && gl.use && gl.bind_buffer &&
           gl.attrib_ptr && gl.enable_attrib && gl.disable_attrib && gl.get_attribiv &&
           gl.get_attrib_ptr && gl.draw_arrays;
}

static int has_extension(const char *name)
{
    const char *ext = (const char *)gl.get_string(GL_EXTENSIONS);
    const size_t n = strlen(name);
    for (const char *p = ext; p && (p = strstr(p, name)); p += n)
        if ((p == ext || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0'))
            return 1;
    return 0;
}

static GLuint off_fb, off_tex, off_depth, off_prog;
static int off_w, off_h;          // the frame, as the title asked for it
static void *off_ctx;             // the context these objects belong to
static int off_active;
static struct present_rect off_rect;
static int off_dh;                // the drawable's height at the last present

static int active_here(void)
{
    return off_active && gl.cur_ctx && gl.cur_ctx() == off_ctx;
}

// The name each of the frame's objects takes in its namespace: the highest
// there is (Mesa keeps ~0 for itself), not the lowest free one glGen* gives.
// Some titles choose their texture names rather than generate them: Unity 4's
// GLES 2 player (Temple Run 2) binds 1, 3, 7, 9 and on as it pleases, and made
// 4x4 images of the frame's texture (1) and of apkenv's portrait texture, 3
// only because the frame had taken 1; nothing it drew was seen. As the highest
// name in use it also keeps glGen* searching from 1 (Mesa 22 otherwise carries
// on above the highest name in use), so a title is given the names it would
// have had without the frame. Generated as before where a GL will not create
// an object on its first bind, as GLES does, or has the name in use.
#define FRAME_NAME 0xFFFFFFFEu

// Mesa 22, like Mali, hands out one past the highest name in use; Mesa keeps
// ~0 for itself and goes on from 1, Mali gives ~0 out. After the frame's
// name a title on Mali was given ~0 (0xffffffff), which apkenv takes for "no
// framebuffer": Temple Run 2 drew nothing under hwgl. Where the GL gives ~0
// next, the frame takes that name too, and the title's names start at 1.
static GLuint frame_name(void (*bind)(GLenum, GLuint), GLenum target, GLboolean (*is)(GLuint),
                         void (*gen)(GLsizei, GLuint *), void (*del)(GLsizei, const GLuint *))
{
    GLuint name = FRAME_NAME;
    if (is && !is(name)) {
        bind(target, name);
        if (is(name)) {
            GLuint after = 0;
            gen(1, &after);
            if (after != 0xFFFFFFFFu && after)
                del(1, &after);
            return name;
        }
    }
    gen(1, &name);
    return name;
}

static void off_release(void)
{
    if (off_ctx && off_ctx == gl.cur_ctx()) {
        if (off_fb) gl.del_fb(1, &off_fb);
        if (off_tex) gl.del_tex(1, &off_tex);
        if (off_depth) gl.del_rb(1, &off_depth);
        if (off_prog) gl.del_program(off_prog);
    }
    off_fb = off_tex = off_depth = off_prog = 0;
    off_active = 0;
    off_ctx = NULL;
}

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = gl.create_shader(type);
    GLint ok = 0;
    gl.shader_source(s, 1, &src, NULL);
    gl.compile(s);
    gl.get_shaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        gl.del_shader(s);
        return 0;
    }
    return s;
}

// The frame's colour, opaque: the compositor shows a title's alpha through the
// card (see pdk_gl_present in gles_oes_shim.c).
static GLuint make_program(void)
{
    static const char vs[] =
        "attribute vec4 a;\n"
        "varying vec2 t;\n"
        "void main() { gl_Position = vec4(a.xy, 0.0, 1.0); t = a.zw; }\n";
    static const char fs[] =
        "precision mediump float;\n"
        "varying vec2 t;\n"
        "uniform sampler2D s;\n"
        "void main() { gl_FragColor = vec4(texture2D(s, t).rgb, 1.0); }\n";
    const GLuint v = shader(GL_VERTEX_SHADER, vs), f = shader(GL_FRAGMENT_SHADER, fs);
    GLuint p = 0;
    if (v && f) {
        p = gl.create_program();
        gl.attach(p, v);
        gl.attach(p, f);
        gl.bind_attrib(p, 0, "a");
        gl.link(p);
        GLint ok = 0;
        gl.get_programiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            gl.del_program(p);
            p = 0;
        }
    }
    if (v) gl.del_shader(v);   // kept until the program goes
    if (f) gl.del_shader(f);
    return p;
}

// Called by the SDL shim after a GL mode-set. Returns 1 when the title now
// draws into a w x h framebuffer of its own, 0 when it draws to the card.
int pdk_gl2_begin(int w, int h);
EXPORT int pdk_gl2_begin(int w, int h)
{
    if (getenv("PDK_GL_NO_OFFSCREEN") || w <= 0 || h <= 0 || w > 4096 || h > 4096)
        return 0;
    if (!load_gl()) {
        fprintf(stderr, "[gles2-frame] GL entry points missing\n");
        return 0;
    }
    void *ctx = gl.cur_ctx();
    if (!ctx)
        return 0;
    // The same context, unless it was destroyed and a new one took its
    // handle (a driver can give a freed context's address to the next one):
    // then the frame's texture is not there and the frame is made anew.
    if (off_active && ctx == off_ctx && w == off_w && h == off_h &&
        (!gl.is_tex || gl.is_tex(off_tex))) {
        gl.bind_fb(GL_FRAMEBUFFER, off_fb);
        gl.viewport(0, 0, w, h);
        return 1;
    }
    // Its objects went with the old context: no names to delete in this one.
    if (off_active && ctx == off_ctx && gl.is_tex && !gl.is_tex(off_tex))
        off_ctx = NULL;
    off_release();
    // a GLES 2 context or later: a GLES 1 one has no shaders
    const char *version = (const char *)gl.get_string(GL_VERSION);
    if (!version || strncmp(version, "OpenGL ES ", 10) != 0 || version[10] < '2')
        return 0;

    // a title's vertex array object, put aside while the frame is drawn
    if (version[10] >= '3')
        NEXT(gl.bind_vao, "glBindVertexArray");
    if (!gl.bind_vao && has_extension("GL_OES_vertex_array_object")) {
        void *(*proc)(const char *) = NULL;
        NEXT(proc, "eglGetProcAddress");
        void *sym = proc ? proc("glBindVertexArrayOES") : NULL;
        memcpy(&gl.bind_vao, &sym, sizeof(gl.bind_vao));
    }

    off_ctx = ctx;
    off_prog = make_program();
    if (!off_prog) {
        fprintf(stderr, "[gles2-frame] no program to present the frame with\n");
        off_release();
        return 0;
    }
    GLint saved_tex = 0, saved_rb = 0;
    gl.getiv(GL_TEXTURE_BINDING_2D, &saved_tex);
    off_tex = frame_name(gl.bind_tex, GL_TEXTURE_2D, gl.is_tex, gl.gen_tex, gl.del_tex);
    gl.bind_tex(GL_TEXTURE_2D, off_tex);
    gl.tex_image(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    gl.tex_parami(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.tex_parami(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.tex_parami(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.tex_parami(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.bind_tex(GL_TEXTURE_2D, (GLuint)saved_tex);

    const int packed = version[10] >= '3' || has_extension("GL_OES_packed_depth_stencil");
    gl.getiv(0x8CA7 /* RENDERBUFFER_BINDING */, &saved_rb);
    off_depth = frame_name(gl.bind_rb, GL_RENDERBUFFER, gl.is_rb, gl.gen_rb, gl.del_rb);
    gl.bind_rb(GL_RENDERBUFFER, off_depth);
    gl.rb_storage(GL_RENDERBUFFER, packed ? GL_DEPTH24_STENCIL8 : GL_DEPTH_COMPONENT16, w, h);
    gl.bind_rb(GL_RENDERBUFFER, (GLuint)saved_rb);

    off_fb = frame_name(gl.bind_fb, GL_FRAMEBUFFER, gl.is_fb, gl.gen_fb, gl.del_fb);
    gl.bind_fb(GL_FRAMEBUFFER, off_fb);
    gl.fb_tex(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, off_tex, 0);
    gl.fb_rb(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, off_depth);
    if (packed)
        gl.fb_rb(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, off_depth);
    const GLenum st = gl.status(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "[gles2-frame] frame %dx%d incomplete (0x%x), drawing to the card\n", w, h, st);
        gl.bind_fb(GL_FRAMEBUFFER, 0);
        off_release();
        return 0;
    }
    off_w = w;
    off_h = h;
    off_active = 1;
    gl.viewport(0, 0, w, h);    // the default viewport is the card's size
    gl.clear(GL_COLOR_BUFFER_BIT);
    if (verbose())
        fprintf(stderr, "[gles2-frame] frame %dx%d (fb %u, %s)\n", w, h, off_fb,
                packed ? "depth24+stencil8" : "depth16");
    return 1;
}

static int drawable_size(int *w, int *h)
{
    void *dpy = gl.cur_dpy();
    void *surf = gl.cur_surf(0x3059 /* EGL_DRAW */);
    if (!dpy || !surf) return 0;
    return gl.query_surf(dpy, surf, 0x3057 /* EGL_WIDTH */, w) &&
           gl.query_surf(dpy, surf, 0x3056 /* EGL_HEIGHT */, h) && *w > 0 && *h > 0;
}

// How the title says the device is held (PDL_SetOrientation, kept by the SDL
// shim), or -1 without that shim: it decides the turn of a portrait frame on a
// square card (present_fit_hint). Asked at every present, as a title may turn
// at any time.
static int title_orientation(void)
{
    static int (*get)(void);
    static int probed;
    if (!probed) {
        const void *sym = dlsym(RTLD_DEFAULT, "pdk_sdl_orientation");
        memcpy(&get, &sym, sizeof(get));
        probed = 1;
    }
    return get ? get() : -1;
}

// Draw the frame onto the card. Called by the SDL shim before every swap.
// Everything it changes is put back: the title knows nothing of this.
void pdk_gl2_present(void);
EXPORT void pdk_gl2_present(void)
{
    if (!active_here())
        return;
    int dw = 0, dh = 0;
    if (!drawable_size(&dw, &dh) ||
        present_fit_hint(off_w, off_h, dw, dh, !getenv("PDK_GL_NO_ROTATE"), title_orientation(), &off_rect) < 0)
        return;
    off_dh = dh;

    static const GLenum caps[] = { 0x0BE2 /* BLEND */, 0x0B71 /* DEPTH_TEST */,
        0x0B90 /* STENCIL_TEST */, 0x0C11 /* SCISSOR_TEST */, 0x0B44 /* CULL_FACE */,
        0x8037 /* POLYGON_OFFSET_FILL */, 0x809E /* SAMPLE_ALPHA_TO_COVERAGE */,
        0x80A0 /* SAMPLE_COVERAGE */ };
    GLboolean was[sizeof(caps) / sizeof(caps[0])];
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); i++) {
        was[i] = gl.is_enabled(caps[i]);
        if (was[i]) gl.disable(caps[i]);
    }
    GLint fb = 0, vp[4] = { 0, 0, 0, 0 }, mask[4] = { 1, 1, 1, 1 }, prog = 0, active = GL_TEXTURE0,
          tex0 = 0, abuf = 0, vao = 0;
    GLint a_on = 0, a_size = 4, a_stride = 0, a_type = GL_FLOAT, a_norm = 0, a_buf = 0;
    void *a_ptr = NULL;
    GLfloat cc[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    gl.getiv(GL_FRAMEBUFFER_BINDING, &fb);
    gl.getiv(GL_VIEWPORT, vp);
    gl.getiv(GL_COLOR_WRITEMASK, mask);
    gl.getfv(GL_COLOR_CLEAR_VALUE, cc);
    gl.getiv(GL_CURRENT_PROGRAM, &prog);
    gl.getiv(GL_ACTIVE_TEXTURE, &active);
    gl.active_tex(GL_TEXTURE0);
    gl.getiv(GL_TEXTURE_BINDING_2D, &tex0);
    gl.getiv(GL_ARRAY_BUFFER_BINDING, &abuf);
    if (gl.bind_vao) {
        gl.getiv(GL_VERTEX_ARRAY_BINDING, &vao);
        gl.bind_vao(0);
    }
    gl.get_attribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &a_on);
    gl.get_attribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &a_size);
    gl.get_attribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &a_stride);
    gl.get_attribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &a_type);
    gl.get_attribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &a_norm);
    gl.get_attribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &a_buf);
    gl.get_attrib_ptr(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &a_ptr);

    // the rectangle in normalised device coordinates, with the frame's texture
    // coordinates at each corner: drawable bottom left, bottom right, top left,
    // top right. Turned, the frame's top is at the drawable's right, or at its
    // left.
    const float x0 = 2.0f * (float)off_rect.x / (float)dw - 1.0f;
    const float x1 = 2.0f * (float)(off_rect.x + off_rect.w) / (float)dw - 1.0f;
    const float y0 = 2.0f * (float)off_rect.y / (float)dh - 1.0f;
    const float y1 = 2.0f * (float)(off_rect.y + off_rect.h) / (float)dh - 1.0f;
    const float upright[16] = { x0, y0, 0.0f, 0.0f,  x1, y0, 1.0f, 0.0f,
                                x0, y1, 0.0f, 1.0f,  x1, y1, 1.0f, 1.0f };
    const float turned[16] = { x0, y0, 1.0f, 0.0f,  x1, y0, 1.0f, 1.0f,
                               x0, y1, 0.0f, 0.0f,  x1, y1, 0.0f, 1.0f };
    const float turned_left[16] = { x0, y0, 0.0f, 1.0f,  x1, y0, 0.0f, 0.0f,
                                    x0, y1, 1.0f, 1.0f,  x1, y1, 1.0f, 0.0f };

    gl.bind_fb(GL_FRAMEBUFFER, 0);
    gl.viewport(0, 0, dw, dh);
    gl.color_mask(1, 1, 1, 1);
    gl.clear_color(0.0f, 0.0f, 0.0f, 1.0f);
    gl.clear(GL_COLOR_BUFFER_BIT);
    gl.use(off_prog);
    gl.bind_tex(GL_TEXTURE_2D, off_tex);
    gl.bind_buffer(GL_ARRAY_BUFFER, 0);
    gl.attrib_ptr(0, 4, GL_FLOAT, 0, 0, off_rect.rotated == PRESENT_TOP_LEFT ? turned_left :
                                        off_rect.rotated ? turned : upright);
    gl.enable_attrib(0);
    gl.draw_arrays(GL_TRIANGLE_STRIP, 0, 4);

    gl.bind_buffer(GL_ARRAY_BUFFER, (GLuint)a_buf);
    gl.attrib_ptr(0, a_size, (GLenum)a_type, (GLboolean)a_norm, a_stride, a_ptr);
    if (!a_on) gl.disable_attrib(0);
    if (gl.bind_vao) gl.bind_vao((GLuint)vao);
    gl.bind_buffer(GL_ARRAY_BUFFER, (GLuint)abuf);
    gl.bind_tex(GL_TEXTURE_2D, (GLuint)tex0);
    gl.active_tex((GLenum)active);
    gl.use((GLuint)prog);
    gl.bind_fb(GL_FRAMEBUFFER, (GLuint)fb);
    gl.clear_color(cc[0], cc[1], cc[2], cc[3]);
    gl.color_mask((GLboolean)mask[0], (GLboolean)mask[1], (GLboolean)mask[2], (GLboolean)mask[3]);
    gl.viewport(vp[0], vp[1], vp[2], vp[3]);
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); i++)
        if (was[i]) gl.enable(caps[i]);
}

// The whole of the frame, from pixels: w x h packed RGBA, its bottom row first.
// For a title that draws into a software surface, which the SDL shim hands
// over this way at each flip; it draws nothing itself. Returns 1, or 0 when
// there is no frame here or it is another size (nothing changed).
int pdk_gl2_upload(const void *rgba, int w, int h);
EXPORT int pdk_gl2_upload(const void *rgba, int w, int h)
{
    if (!rgba || !active_here() || w != off_w || h != off_h)
        return 0;
    GLint tex = 0, align = 4;
    gl.getiv(GL_TEXTURE_BINDING_2D, &tex);
    gl.getiv(GL_UNPACK_ALIGNMENT, &align);
    gl.bind_tex(GL_TEXTURE_2D, off_tex);
    gl.pixel_store(GL_UNPACK_ALIGNMENT, 4);     // RGBA rows: always a multiple of 4
    gl.tex_sub_image(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    gl.pixel_store(GL_UNPACK_ALIGNMENT, align);
    gl.bind_tex(GL_TEXTURE_2D, (GLuint)tex);
    return 1;
}

// A touch at window point (wx, wy) in the title's frame, for the SDL shim.
// Returns 1 with *fx, *fy set while the frame is presented, 0 otherwise.
int pdk_gl2_map_point(int wx, int wy, int *fx, int *fy);
EXPORT int pdk_gl2_map_point(int wx, int wy, int *fx, int *fy)
{
    if (!off_active || off_dh <= 0)
        return 0;
    return present_map_point(&off_rect, off_w, off_h, off_dh, wx, wy, fx, fy) >= 0;
}

// The frame's size on the card, for scaling relative motion. 1 while presented.
int pdk_gl2_frame_size(int *w, int *h);
EXPORT int pdk_gl2_frame_size(int *w, int *h)
{
    if (!off_active || off_rect.w <= 0 || off_rect.h <= 0)
        return 0;
    if (w) *w = off_rect.w;
    if (h) *h = off_rect.h;
    return 1;
}

// How the frame is turned on the card while presented: 0, PRESENT_TOP_RIGHT or
// PRESENT_TOP_LEFT. For the SDL shim, which turns drags and the
// accelerometer with it.
int pdk_gl2_frame_turn(void);
EXPORT int pdk_gl2_frame_turn(void)
{
    return off_active ? off_rect.rotated : 0;
}

// The title's framebuffer 0 is ours.
EXPORT void glBindFramebuffer(GLenum target, GLuint fb)
{
    NEXT(gl.bind_fb, "glBindFramebuffer");
    if (!gl.bind_fb) return;
    gl.bind_fb(target, (fb == 0 && active_here()) ? off_fb : fb);
}

EXPORT void glGetIntegerv(GLenum pname, GLint *params)
{
    NEXT(gl.getiv, "glGetIntegerv");
    if (!gl.getiv) return;
    gl.getiv(pname, params);
    if ((pname == GL_FRAMEBUFFER_BINDING || pname == GL_READ_FRAMEBUFFER_BINDING) && params &&
        (GLuint)*params == off_fb && active_here())
        *params = 0;
}

// --- compressed textures the Palm GPUs took and Mesa does not ---------------
//
// As in gles_oes_shim.c: ATC (the TouchPad's Adreno) and PVRTC (the Pre's
// PowerVR) decoded to RGBA and uploaded in their place; every other format
// goes to Mesa as it is.

EXPORT void glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat,
                                   GLsizei width, GLsizei height, GLint border,
                                   GLsizei imageSize, const void *data)
{
    static void (*real)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
    NEXT(real, "glCompressedTexImage2D");
    if (texdecode_supported(internalformat) && imageSize >= 0 && border == 0) {
        NEXT(gl.tex_image, "glTexImage2D");
        uint8_t *rgba = (width > 0 && height > 0 && width <= 4096 && height <= 4096)
            ? malloc((size_t)width * (size_t)height * 4) : NULL;
        if (rgba && gl.tex_image &&
            texdecode_rgba(internalformat, width, height, data, (size_t)imageSize, rgba) == 0) {
            if (verbose())
                fprintf(stderr, "[gles2-frame] decoded 0x%x %dx%d level %d to RGBA\n",
                        internalformat, width, height, level);
            gl.tex_image(target, level, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            free(rgba);
            return;
        }
        free(rgba);
        if (verbose())
            fprintf(stderr, "[gles2-frame] could not decode 0x%x %dx%d (%d bytes), passing it on\n",
                    internalformat, width, height, imageSize);
    }
    if (real)
        real(target, level, internalformat, width, height, border, imageSize, data);
}

// Titles choose how to load their art from GL_EXTENSIONS, so name the formats
// decoded above as the Palm GPUs did. A string that changes (a new context)
// gets a new copy; earlier copies stay valid, as GL promises for glGetString.
EXPORT const unsigned char *glGetString(GLenum name)
{
    static const unsigned char *seen;
    static const char *ours;
    NEXT(gl.get_string, "glGetString");
    const unsigned char *r = gl.get_string ? gl.get_string(name) : NULL;
    if (name != GL_EXTENSIONS || !r)
        return r;
    if (r != seen) {
        ours = texdecode_extensions((const char *)r);   // NULL: it has them already
        seen = r;
    }
    return ours ? (const unsigned char *)ours : r;
}

// --- shaders the Palm GPUs' compilers took --------------------------------
//
// The source, joined into one string, goes on with glsl_fixup's changes when
// it has any; otherwise as the title gave it.
EXPORT void glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string,
                           const GLint *length)
{
    NEXT(gl.shader_source, "glShaderSource");
    if (!gl.shader_source)
        return;
    size_t total = 0;
    int whole = count > 0 && string != NULL;
    for (GLsizei i = 0; whole && i < count; i++) {
        if (!string[i]) {
            whole = 0;
            break;
        }
        const size_t n = length && length[i] >= 0 ? (size_t)length[i] : strlen(string[i]);
        if (n > (size_t)-1 / 2 - total)
            whole = 0;
        else
            total += n;
    }
    char *joined = whole ? malloc(total + 1) : NULL;
    if (joined) {
        size_t at = 0;
        for (GLsizei i = 0; i < count; i++) {
            const size_t n = length && length[i] >= 0 ? (size_t)length[i] : strlen(string[i]);
            memcpy(joined + at, string[i], n);
            at += n;
        }
        joined[at] = '\0';
        char *fixed = glsl_fixup(joined, at);
        free(joined);
        if (fixed) {
            if (verbose())
                fprintf(stderr, "[gles2-frame] shader %u: text after #endif/#else taken out\n", shader);
            const GLchar *one = fixed;
            gl.shader_source(shader, 1, &one, NULL);
            free(fixed);
            return;
        }
    }
    gl.shader_source(shader, count, string, length);
}
