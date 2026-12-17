// libGLES_CM shim - GLES1 extension entry points that Mesa does not export.
//
// Palm's libGLES_CM.so exported the GL_OES_framebuffer_object functions as ordinary
// dynamic symbols, so games link against them directly. Mesa/libglvnd only exposes
// extension entry points through eglGetProcAddress, so those links fail:
//
//     ./tw09: symbol lookup error: undefined symbol: glGenFramebuffersOES
//
// This builds AS libGLES_CM.so with libGLESv1_CM.so.1 as a NEEDED dependency, so
// core GLES1 still resolves through the dependency graph and we only have to supply
// the missing extension symbols. Each is resolved lazily: the OES name first, then
// the unsuffixed core name, which is the same entry point in Mesa.

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <dlfcn.h>
#include <stdint.h>
#include <string.h>
#include "texdecode.h"
#include "present_geom.h"

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLsizei;
typedef int GLint;

void *eglGetProcAddress(const char *name);

static int verbose(void)
{
    static int v = -1;
    if (v < 0) v = getenv("PDK_GLES_DEBUG") ? 1 : 0;
    return v;
}

// libEGL's eglGetProcAddress, not ours further down, which would hand back
// this library's own glBindFramebufferOES for itself.
typedef void *(*get_proc_fn)(const char *);

static get_proc_fn egl_get_proc(void)
{
    static get_proc_fn fn;
    get_proc_fn f = __atomic_load_n(&fn, __ATOMIC_ACQUIRE);
    if (f)
        return f;
    const void *p = dlsym(RTLD_NEXT, "eglGetProcAddress");
    if (!p) {
        void *egl = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_NOLOAD);
        if (egl) {
            p = dlsym(egl, "eglGetProcAddress");
            dlclose(egl);    // only the reference just taken: the GL library keeps its own
        }
    }
    if (!p)
        return NULL;
    memcpy(&f, &p, sizeof(f));
    __atomic_store_n(&fn, f, __ATOMIC_RELEASE);
    return f;
}

static void *real_proc(const char *name)
{
    const get_proc_fn f = egl_get_proc();
    return f ? f(name) : NULL;
}

static void *resolve(const char *oes, const char *core)
{
    void *p = real_proc(oes);
    if (!p) p = real_proc(core);
    if (!p) p = dlsym(RTLD_DEFAULT, core);
    if (!p)
        fprintf(stderr, "[gles-shim] FATAL: cannot resolve %s / %s\n", oes, core);
    else if (verbose())
        fprintf(stderr, "[gles-shim] %s -> %p\n", oes, p);
    return p;
}

// --- upscaling fixed-mode titles to the panel ------------------------------
//
// A title that hardcodes a Palm-era mode (Monopoly asks for 320x480) gets a
// fullscreen window from the SDL shim, but that only makes the WINDOW the size
// of the panel. sdl12-compat scales the 1.2 *surface* it owns; a GL title draws
// straight into the window through its own context, so its glViewport(0,0,320,480)
// lands in one corner of an 800x1280 drawable and the game is a small rectangle.
//
// So scale the viewport here instead: the game keeps drawing in its own
// coordinate space and every viewport it sets is mapped onto the real drawable.
// Sub-viewports (mini-maps, split panes) scale by the same factor rather than
// each being stretched to the full screen, which is why this multiplies through
// the mode rather than substituting the drawable size.
//
// Only when framebuffer 0 is bound. That single test keeps the two cases apart:
// a bound FBO means the app is rendering to a texture (scaling it would render
// at the wrong size into a small target), or that sdl12-compat's own OpenGL
// scaling is active - in which case it already owns the problem and this must
// keep its hands off.

#define GL_FRAMEBUFFER_BINDING_OES 0x8CA6
#define EGL_HEIGHT 0x3056
#define EGL_WIDTH  0x3057
#define EGL_DRAW   0x3059

extern void *eglGetCurrentDisplay(void);
extern void *eglGetCurrentSurface(int readdraw);
extern unsigned int eglQuerySurface(void *dpy, void *surf, int attr, int *value);

// Per-axis, deliberately. The game maps its world onto the viewport with glOrthof,
// and a viewport covering the whole panel stretches 2:3 artwork onto a 5:8 screen.
// Scissor rectangles have to follow exactly that mapping - a uniform scale with
// letterbox offsets would be geometrically prettier and would clip the wrong pixels.
static int scale_ready;      // 0 not yet resolved, 1 scaling, -1 disabled
static double gl_sx = 1.0, gl_sy = 1.0;
// Letterbox offsets, in drawable pixels, that centre the scaled image.
static double gl_ox = 0.0, gl_oy = 0.0;

static int env_int(const char *name)
{
    const char *s = getenv(name);
    return s ? atoi(s) : 0;
}

static int fbo_bound(void)
{
    static void (*fn)(GLenum, GLint *);
    if (!fn) fn = (void (*)(GLenum, GLint *))dlsym(RTLD_NEXT, "glGetIntegerv");
    if (!fn) return 0;
    GLint fb = 0;
    fn(GL_FRAMEBUFFER_BINDING_OES, &fb);
    return fb != 0;
}

// The drawable, not the panel: what the game is actually rendering into.
static int drawable_size(int *w, int *h)
{
    void *dpy = eglGetCurrentDisplay();
    void *surf = eglGetCurrentSurface(EGL_DRAW);
    if (!dpy || !surf) return 0;
    return eglQuerySurface(dpy, surf, EGL_WIDTH, w)
        && eglQuerySurface(dpy, surf, EGL_HEIGHT, h) && *w > 0 && *h > 0;
}

// vw/vh are the first viewport the game asks for, used as its logical size when
// the SDL shim has not published a mode (a title that never calls SetVideoMode).
static void resolve_scale(int vw, int vh)
{
    int dw = 0, dh = 0;
    int mw = env_int("PDK_GL_MODE_WIDTH"), mh = env_int("PDK_GL_MODE_HEIGHT");

    scale_ready = -1;
    if (getenv("PDK_NO_GL_SCALE")) return;
    if (mw <= 0 || mh <= 0) { mw = vw; mh = vh; }
    if (mw <= 0 || mh <= 0) return;
    if (!drawable_size(&dw, &dh)) {
        if (verbose()) fprintf(stderr, "[gles-shim] no EGL drawable, not scaling\n");
        return;
    }

    if (verbose())
        fprintf(stderr, "[gles-shim] viewport %dx%d, mode %dx%d, drawable %dx%d\n",
                vw, vh, mw, mh, dw, dh);

    if (dw <= mw && dh <= mh) return;   // nothing to gain

    // One scale for both axes, not dw/mw and dh/mh separately. These titles have
    // a fixed 4:3 or 2:3 layout; stretching each axis to fill the panel distorts
    // everything on it. On a 1080x2220 phone a 320x480 title came out at
    // 3.375 x 4.625 - visibly wrong. Take the smaller factor and centre what is
    // left over, so the aspect ratio survives and the remainder is letterboxed.
    // PDK_GL_STRETCH=1 restores the fill-the-panel behaviour.
    double sx = (double)dw / (double)mw;
    double sy = (double)dh / (double)mh;

    if (getenv("PDK_GL_STRETCH")) {
        gl_sx = sx; gl_sy = sy;
        gl_ox = gl_oy = 0.0;
    } else {
        double s = (sx < sy) ? sx : sy;
        gl_sx = gl_sy = s;
        gl_ox = ((double)dw - (double)mw * s) / 2.0;
        gl_oy = ((double)dh - (double)mh * s) / 2.0;
    }
    scale_ready = 1;

    if (verbose())
        fprintf(stderr, "[gles-shim] scaling GL rects by %.3f x %.3f, offset %.0f,%.0f\n",
                gl_sx, gl_sy, gl_ox, gl_oy);
}

static int scaling_active(int w, int h)
{
    if (fbo_bound()) return 0;
    if (!scale_ready) resolve_scale(w, h);
    return scale_ready == 1;
}

void glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    static void (*fn)(GLint, GLint, GLsizei, GLsizei);
    if (!fn) fn = (void (*)(GLint, GLint, GLsizei, GLsizei))dlsym(RTLD_NEXT, "glViewport");
    if (!fn) return;

    if (scaling_active(w, h)) {
        GLint nx = (GLint)(gl_ox + x * gl_sx), ny = (GLint)(gl_oy + y * gl_sy);
        GLsizei nw = (GLsizei)(w * gl_sx), nh = (GLsizei)(h * gl_sy);
        if (verbose())
            fprintf(stderr, "[gles-shim] glViewport(%d,%d,%d,%d) -> (%d,%d,%d,%d)\n",
                    x, y, w, h, nx, ny, nw, nh);
        fn(nx, ny, nw, nh);
        return;
    }
    fn(x, y, w, h);
}

// Scissor rectangles are in the same window space as the viewport, so they have
// to move with it or the game clips away everything it just drew.
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
    static void (*fn)(GLint, GLint, GLsizei, GLsizei);
    if (!fn) fn = (void (*)(GLint, GLint, GLsizei, GLsizei))dlsym(RTLD_NEXT, "glScissor");
    if (!fn) return;

    // Resolve from the published mode only (0,0 as the fallback size, so nothing
    // happens without it): a scissor rectangle is a sub-region of the game's
    // screen, not its size, so it cannot stand in for the mode the way a viewport
    // can. This is the wrapper that matters for titles which never set a viewport.
    if (!fbo_bound() && (scale_ready ? scale_ready == 1 : (resolve_scale(0, 0), scale_ready == 1))) {
        int mw = env_int("PDK_GL_MODE_WIDTH"), mh = env_int("PDK_GL_MODE_HEIGHT");

        // Only rectangles expressed in the game's own coordinate space get scaled.
        // A title that computes its scissor from glGetIntegerv(GL_VIEWPORT) - and
        // the viewport already covers the whole panel - hands us window-space
        // numbers, and scaling those again pushes whatever it was clipping to
        // clean off the screen. That looks like missing menus rather than a
        // clipping bug, so it is worth being conservative here: anything that does
        // not fit inside the mode is assumed to be window space already.
        int in_mode_space = (mw <= 0 || mh <= 0) ||
                            ((long)x + w <= mw && (long)y + h <= mh);

        if (verbose()) {
            static int seen;
            if (seen < 20) {
                fprintf(stderr, "[gles-shim] glScissor(%d,%d,%d,%d) %s\n", x, y, w, h,
                        in_mode_space ? "-> scaled" : "-> passed through (window space)");
                seen++;
            }
        }

        if (in_mode_space) {
            fn((GLint)(gl_ox + x * gl_sx), (GLint)(gl_oy + y * gl_sy),
               (GLsizei)(w * gl_sx), (GLsizei)(h * gl_sy));
            return;
        }
    }
    fn(x, y, w, h);
}

// Most of these titles never call glViewport at all: they set up a projection with
// glOrthof in their own coordinate space and take whatever viewport the context
// came up with. That is why the wrapper above can be correct and still never fire.
//
// So enforce the viewport where drawing actually happens. glClear is called at the
// top of every frame by all of them, which makes it the one reliable hook. If the
// context handed the game a viewport smaller than the drawable, widen it to the
// whole drawable: the glOrthof projection then maps the game's world onto the full
// panel, which is precisely the scaling that is wanted.
//
// Rechecked periodically rather than only at startup, because the drawable can
// change size while the game runs: LSM rotates by swapping the shell's logical
// size, so a card goes from portrait to landscape and the client is simply handed
// a different surface. The viewport the game never sets would otherwise stay at
// the pre-rotation size and the picture would be wrong from then on.
//
// Not every frame: glGetIntegerv forces a pipeline sync, and at the frame rates
// these titles get that is not free. Once every VIEWPORT_CHECK_FRAMES is enough -
// a rotation is a human-scale event, and the animation takes 500ms.
#define GL_VIEWPORT 0x0BA2
#define VIEWPORT_CHECK_FRAMES 30

void glClear(unsigned int mask)
{
    static void (*fn)(unsigned int);
    static unsigned frames;
    static int last_dw, last_dh;
    if (!fn) fn = (void (*)(unsigned int))dlsym(RTLD_NEXT, "glClear");
    if (!fn) return;

    if ((frames % VIEWPORT_CHECK_FRAMES) == 0 && !fbo_bound()) {
        static void (*getiv)(GLenum, GLint *);
        if (!getiv) getiv = (void (*)(GLenum, GLint *))dlsym(RTLD_NEXT, "glGetIntegerv");
        int dw = 0, dh = 0;
        GLint vp[4] = { 0, 0, 0, 0 };
        if (getiv) getiv(GL_VIEWPORT, vp);
        if (drawable_size(&dw, &dh)) {
            const int resized = (dw != last_dw || dh != last_dh);
            if (resized) {
                if (verbose())
                    fprintf(stderr, "[gles-shim] drawable %s: %dx%d (viewport %dx%d)\n",
                            last_dw ? "resized" : "is", dw, dh, vp[2], vp[3]);
                last_dw = dw;
                last_dh = dh;
                // The mode-to-drawable ratio moved with it, so the scissor and
                // viewport factors have to be worked out again.
                scale_ready = 0;
            }
            if ((vp[2] != dw || vp[3] != dh) && !getenv("PDK_NO_GL_SCALE")) {
                static void (*setvp)(GLint, GLint, GLsizei, GLsizei);
                if (!setvp)
                    setvp = (void (*)(GLint, GLint, GLsizei, GLsizei))dlsym(RTLD_NEXT, "glViewport");
                if (setvp) {
                    if (resized && verbose())
                        fprintf(stderr, "[gles-shim] setting viewport to %dx%d\n", dw, dh);
                    setvp(0, 0, dw, dh);
                }
            }
        }
    }
    frames++;

    fn(mask);
}

// Each wrapper caches its target on first use.
#define FWD(ret, oesname, corename, params, args)                      \
    ret oesname params {                                               \
        static ret (*fn) params;                                       \
        if (!fn) fn = (ret (*) params)resolve(#oesname, #corename);    \
        if (!fn) return (ret)0;                                        \
        return fn args;                                                \
    }

#define FWD_VOID(oesname, corename, params, args)                      \
    void oesname params {                                              \
        static void (*fn) params;                                      \
        if (!fn) fn = (void (*) params)resolve(#oesname, #corename);   \
        if (fn) fn args;                                               \
    }

FWD_VOID(glGenFramebuffersOES,  glGenFramebuffers,
         (GLsizei n, GLuint *fb), (n, fb))
FWD_VOID(glDeleteFramebuffersOES, glDeleteFramebuffers,
         (GLsizei n, const GLuint *fb), (n, fb))
FWD_VOID(glGenRenderbuffersOES, glGenRenderbuffers,
         (GLsizei n, GLuint *rb), (n, rb))
FWD_VOID(glDeleteRenderbuffersOES, glDeleteRenderbuffers,
         (GLsizei n, const GLuint *rb), (n, rb))
FWD_VOID(glBindRenderbufferOES, glBindRenderbuffer,
         (GLenum target, GLuint rb), (target, rb))
FWD_VOID(glRenderbufferStorageOES, glRenderbufferStorage,
         (GLenum target, GLenum fmt, GLsizei w, GLsizei h), (target, fmt, w, h))
FWD_VOID(glFramebufferRenderbufferOES, glFramebufferRenderbuffer,
         (GLenum target, GLenum att, GLenum rbtarget, GLuint rb),
         (target, att, rbtarget, rb))
FWD_VOID(glFramebufferTexture2DOES, glFramebufferTexture2D,
         (GLenum target, GLenum att, GLenum textarget, GLuint tex, GLint level),
         (target, att, textarget, tex, level))
FWD(GLenum, glCheckFramebufferStatusOES, glCheckFramebufferStatus,
    (GLenum target), (target))
FWD_VOID(glGetFramebufferAttachmentParameterivOES, glGetFramebufferAttachmentParameteriv,
         (GLenum target, GLenum att, GLenum pname, GLint *params),
         (target, att, pname, params))
FWD_VOID(glGetRenderbufferParameterivOES, glGetRenderbufferParameteriv,
         (GLenum target, GLenum pname, GLint *params), (target, pname, params))
FWD_VOID(glGenerateMipmapOES, glGenerateMipmap, (GLenum target), (target))

// --- GL_OES_matrix_palette (13 titles link these) --------------------------
// Skeletal animation via a matrix palette. Mesa may not implement the extension
// at all, in which case resolve() logs and the call becomes a no-op: the model
// renders wrong rather than the app failing to load, which is the better failure.
FWD_VOID(glCurrentPaletteMatrixOES, glCurrentPaletteMatrixARB,
         (GLuint index), (index))
FWD_VOID(glMatrixIndexPointerOES, glMatrixIndexPointerARB,
         (GLint size, GLenum type, GLsizei stride, const void *p), (size, type, stride, p))
FWD_VOID(glWeightPointerOES, glWeightPointerARB,
         (GLint size, GLenum type, GLsizei stride, const void *p), (size, type, stride, p))
FWD_VOID(glLoadPaletteFromModelViewMatrixOES, glLoadPaletteFromModelViewMatrixOES,
         (void), ())

// --- remaining framebuffer-object queries ----------------------------------
FWD(unsigned char, glIsFramebufferOES,  glIsFramebuffer,  (GLuint fb), (fb))
FWD(unsigned char, glIsRenderbufferOES, glIsRenderbuffer, (GLuint rb), (rb))

// --- GL_OES_draw_texture ---------------------------------------------------
FWD_VOID(glDrawTexiOES,  glDrawTexiOES,  (GLint x, GLint y, GLint z, GLint w, GLint h), (x,y,z,w,h))
FWD_VOID(glDrawTexfOES,  glDrawTexfOES,  (float x, float y, float z, float w, float h), (x,y,z,w,h))
FWD_VOID(glDrawTexsOES,  glDrawTexsOES,  (short x, short y, short z, short w, short h), (x,y,z,w,h))
FWD_VOID(glDrawTexxOES,  glDrawTexxOES,  (GLint x, GLint y, GLint z, GLint w, GLint h), (x,y,z,w,h))
FWD_VOID(glDrawTexivOES, glDrawTexivOES, (const GLint *c), (c))
FWD_VOID(glDrawTexfvOES, glDrawTexfvOES, (const float *c), (c))
FWD_VOID(glDrawTexsvOES, glDrawTexsvOES, (const short *c), (c))
FWD_VOID(glDrawTexxvOES, glDrawTexxvOES, (const GLint *c), (c))

// --- compressed textures the Palm GPUs took and Mesa does not ---------------
//
// Titles upload their art in the format of the GPU they were built for: ATC on
// the TouchPad's Adreno, PVRTC on the Pre's PowerVR. Mesa answers both with
// GL_INVALID_ENUM and the texture stays empty, so Shrek Kart HD and Avatar draw
// white where their art should be. Decode those here (texdecode.c) and upload
// RGBA in their place; every other format goes to Mesa as it is.

#define GL_RGBA          0x1908
#define GL_UNSIGNED_BYTE 0x1401

void glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat,
                            GLsizei width, GLsizei height, GLint border,
                            GLsizei imageSize, const void *data)
{
    static void (*real)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
    static void (*teximage)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    if (!real) {
        void *s = dlsym(RTLD_NEXT, "glCompressedTexImage2D");
        memcpy(&real, &s, sizeof(real));
    }

    if (texdecode_supported(internalformat) && imageSize >= 0 && border == 0) {
        if (!teximage) {
            void *s = dlsym(RTLD_NEXT, "glTexImage2D");
            memcpy(&teximage, &s, sizeof(teximage));
        }
        uint8_t *rgba = (width > 0 && height > 0 && width <= 4096 && height <= 4096)
            ? malloc((size_t)width * (size_t)height * 4) : NULL;
        if (rgba && teximage &&
            texdecode_rgba(internalformat, width, height, data, (size_t)imageSize, rgba) == 0) {
            if (verbose())
                fprintf(stderr, "[gles-shim] decoded 0x%x %dx%d level %d to RGBA\n",
                        internalformat, width, height, level);
            teximage(target, level, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            free(rgba);
            return;
        }
        free(rgba);
        if (verbose())
            fprintf(stderr, "[gles-shim] could not decode 0x%x %dx%d (%d bytes), passing it on\n",
                    internalformat, width, height, imageSize);
    }
    if (real)
        real(target, level, internalformat, width, height, border, imageSize, data);
}

// Titles choose how to load their art from GL_EXTENSIONS. Asphalt 5 looks for
// GL_IMG_texture_compression_pvrtc; without it, it creates every track, car and
// sky texture with no data (all 176 of a race), and the race is drawn black.
// The formats are decoded above, so name them as the Palm GPUs did. A string
// that changes (a new context) gets a new copy; earlier copies stay valid, as
// GL promises for what glGetString returns.
const unsigned char *glGetString(GLenum name)
{
    static const unsigned char *(*real)(GLenum);
    static const unsigned char *seen;
    static char *ours;
    if (!real) {
        void *s = dlsym(RTLD_NEXT, "glGetString");
        memcpy(&real, &s, sizeof(real));
    }
    const unsigned char *r = real ? real(name) : NULL;
    if (name != 0x1F03 /* GL_EXTENSIONS */ || !r)
        return r;
    if (r != seen) {
        char *s = texdecode_extensions((const char *)r);
        ours = s;                           // NULL: Mesa's string has them already
        seen = r;
        if (s && verbose())
            fprintf(stderr, "[gles-shim] GL_EXTENSIONS: adding %s and %s\n",
                    TEX_EXT_PVRTC, TEX_EXT_ATC);
    }
    return ours ? (const unsigned char *)ours : r;
}

// --- the title's own framebuffer ------------------------------------------
//
// A Palm title draws for the screen it asked for (320x480, 1024x768, ...) in
// that screen's window coordinates: its viewport, its scissor rectangles,
// glCopyTexImage2D and glReadPixels all assume framebuffer 0 is that size. The
// card it gets here is 720x1390 or so. Moving viewports and scissors after the
// fact (above) only ever covered part of that: a copy from the screen read the
// wrong pixels, and a title that set its viewport for an FBO and drew to the
// screen through it stayed in a corner.
//
// So give it a framebuffer of exactly the size it asked for, and let it believe
// that is framebuffer 0: binding 0 binds it, and asking which is bound answers
// 0. At each swap (pdk_gl_present, called by the SDL shim before it swaps) the
// frame is drawn onto the real framebuffer 0 at one scale, centred, with bars,
// and touches are mapped back with the same rectangle (pdk_gl_map_point).
//
// pdk_gl_begin is called by the SDL shim once SDL_SetVideoMode has made the
// context. Where something is missing (no FBO extension, no draw_texture, an
// incomplete framebuffer) it declines and the viewport scaling above stays.

#define GL_FRAMEBUFFER_OES          0x8D40
#define GL_RENDERBUFFER_OES         0x8D41
#define GL_COLOR_ATTACHMENT0_OES    0x8CE0
#define GL_DEPTH_ATTACHMENT_OES     0x8D00
#define GL_STENCIL_ATTACHMENT_OES   0x8D20
#define GL_DEPTH24_STENCIL8_OES     0x88F0
#define GL_DEPTH_COMPONENT16_OES    0x81A5
#define GL_FRAMEBUFFER_COMPLETE_OES 0x8CD5
#define GL_TEXTURE_2D               0x0DE1
#define GL_TEXTURE_BINDING_2D       0x8069
#define GL_TEXTURE_MIN_FILTER       0x2801
#define GL_TEXTURE_MAG_FILTER       0x2800
#define GL_TEXTURE_WRAP_S           0x2802
#define GL_TEXTURE_WRAP_T           0x2803
#define GL_LINEAR                   0x2601
#define GL_CLAMP_TO_EDGE            0x812F
#define GL_TEXTURE_CROP_RECT_OES    0x8B9D
#define GL_TEXTURE_ENV              0x2300
#define GL_TEXTURE_ENV_MODE         0x2200
#define GL_REPLACE                  0x1E01
#define GL_ACTIVE_TEXTURE           0x84E0
#define GL_TEXTURE0                 0x84C0
#define GL_MAX_TEXTURE_UNITS        0x84E2
#define GL_COLOR_BUFFER_BIT         0x4000
#define GL_COLOR_CLEAR_VALUE        0x0C22
#define GL_COLOR_WRITEMASK          0x0C23
#define GL_COMBINE                  0x8570
#define GL_COMBINE_RGB              0x8571
#define GL_COMBINE_ALPHA            0x8572
#define GL_SRC0_RGB                 0x8580
#define GL_SRC0_ALPHA               0x8588
#define GL_OPERAND0_RGB             0x8590
#define GL_OPERAND0_ALPHA           0x8598
#define GL_CONSTANT                 0x8576
#define GL_TEXTURE_ENV_COLOR        0x2201
#define GL_SRC_COLOR                0x0300
#define GL_SRC_ALPHA                0x0302
#define GL_EXTENSIONS               0x1F03

extern void *eglGetCurrentContext(void);

// Mesa's own entry points, past this library's wrappers of the same names.
static void *next(const char *name)
{
    void *p = dlsym(RTLD_NEXT, name);
    if (!p && verbose()) fprintf(stderr, "[gles-shim] no %s\n", name);
    return p;
}
#define NEXT(var, name) do { if (!(var)) { void *s_ = next(name); memcpy(&(var), &s_, sizeof(var)); } } while (0)
#define OES(var, name, core) do { if (!(var)) { void *s_ = resolve(name, core); memcpy(&(var), &s_, sizeof(var)); } } while (0)

static struct {
    void (*bind_fb)(GLenum, GLuint);
    void (*gen_fb)(GLsizei, GLuint *);
    void (*del_fb)(GLsizei, const GLuint *);
    void (*gen_rb)(GLsizei, GLuint *);
    void (*del_rb)(GLsizei, const GLuint *);
    void (*bind_rb)(GLenum, GLuint);
    void (*rb_storage)(GLenum, GLenum, GLsizei, GLsizei);
    void (*fb_rb)(GLenum, GLenum, GLenum, GLuint);
    void (*fb_tex)(GLenum, GLenum, GLenum, GLuint, GLint);
    GLenum (*status)(GLenum);
    void (*draw_tex)(GLint, GLint, GLint, GLint, GLint);
    void (*getiv)(GLenum, GLint *);
    void (*viewport)(GLint, GLint, GLsizei, GLsizei);
    void (*clear)(unsigned);
    void (*clear_color)(float, float, float, float);
    void (*color_mask)(unsigned char, unsigned char, unsigned char, unsigned char);
    void (*enable)(GLenum);
    void (*disable)(GLenum);
    unsigned char (*is_enabled)(GLenum);
    void (*active_tex)(GLenum);
    void (*bind_tex)(GLenum, GLuint);
    void (*gen_tex)(GLsizei, GLuint *);
    void (*del_tex)(GLsizei, const GLuint *);
    unsigned char (*is_tex)(GLuint);
    void (*tex_image)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    void (*tex_parami)(GLenum, GLenum, GLint);
    void (*tex_paramiv)(GLenum, GLenum, const GLint *);
    void (*tex_envi)(GLenum, GLenum, GLint);
    void (*get_tex_enviv)(GLenum, GLenum, GLint *);
    const unsigned char *(*get_string)(GLenum);
    void (*getfv)(GLenum, float *);                         // optional
    void (*tex_envfv)(GLenum, GLenum, const float *);       // optional
    void (*get_tex_envfv)(GLenum, GLenum, float *);         // optional
} gl;

static GLuint off_fb, off_tex, off_depth;
static int off_w, off_h;          // the frame, as the title asked for it
static void *off_ctx;             // the context these objects belong to
static int off_active;
static struct present_rect off_rect;
static int off_dh;                // the drawable's height at the last present

static int load_gl(void)
{
    OES(gl.bind_fb, "glBindFramebufferOES", "glBindFramebuffer");
    OES(gl.gen_fb, "glGenFramebuffersOES", "glGenFramebuffers");
    OES(gl.del_fb, "glDeleteFramebuffersOES", "glDeleteFramebuffers");
    OES(gl.gen_rb, "glGenRenderbuffersOES", "glGenRenderbuffers");
    OES(gl.del_rb, "glDeleteRenderbuffersOES", "glDeleteRenderbuffers");
    OES(gl.bind_rb, "glBindRenderbufferOES", "glBindRenderbuffer");
    OES(gl.rb_storage, "glRenderbufferStorageOES", "glRenderbufferStorage");
    OES(gl.fb_rb, "glFramebufferRenderbufferOES", "glFramebufferRenderbuffer");
    OES(gl.fb_tex, "glFramebufferTexture2DOES", "glFramebufferTexture2D");
    OES(gl.status, "glCheckFramebufferStatusOES", "glCheckFramebufferStatus");
    OES(gl.draw_tex, "glDrawTexiOES", "glDrawTexiOES");
    NEXT(gl.getiv, "glGetIntegerv");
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
    NEXT(gl.del_tex, "glDeleteTextures");
    NEXT(gl.is_tex, "glIsTexture");
    NEXT(gl.tex_image, "glTexImage2D");
    NEXT(gl.tex_parami, "glTexParameteri");
    NEXT(gl.tex_paramiv, "glTexParameteriv");
    NEXT(gl.tex_envi, "glTexEnvi");
    NEXT(gl.get_tex_enviv, "glGetTexEnviv");
    NEXT(gl.get_string, "glGetString");
    NEXT(gl.getfv, "glGetFloatv");
    NEXT(gl.tex_envfv, "glTexEnvfv");
    NEXT(gl.get_tex_envfv, "glGetTexEnvfv");
    return gl.bind_fb && gl.gen_fb && gl.del_fb && gl.gen_rb && gl.del_rb && gl.bind_rb &&
           gl.rb_storage && gl.fb_rb && gl.fb_tex && gl.status && gl.draw_tex && gl.getiv &&
           gl.viewport && gl.clear && gl.clear_color && gl.color_mask && gl.enable &&
           gl.disable && gl.is_enabled && gl.active_tex && gl.bind_tex && gl.gen_tex &&
           gl.del_tex && gl.is_tex && gl.tex_image && gl.tex_parami && gl.tex_paramiv && gl.tex_envi &&
           gl.get_tex_enviv && gl.get_string;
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

static void off_release(void)
{
    if (off_ctx && off_ctx == eglGetCurrentContext()) {
        if (off_fb) gl.del_fb(1, &off_fb);
        if (off_tex) gl.del_tex(1, &off_tex);
        if (off_depth) gl.del_rb(1, &off_depth);
    }
    off_fb = off_tex = off_depth = 0;
    off_active = 0;
    off_ctx = NULL;
}

// The frame's texture takes the highest name there is (Mesa keeps ~0 for
// itself), as libgles2frame's objects do, not the lowest free one glGenTextures
// gives. GLES 1 lets a title bind a name it never generated, and GLQuake's
// engine (Quake HD) names its textures 1, 2, 3 ... itself: the frame's texture
// was 1, the title's first upload replaced it, the frame's framebuffer went
// incomplete and the card showed white. As the highest name in use it also
// keeps glGenTextures searching from 1 (Mesa 22 otherwise carries on above the
// highest name in use), so a title is given the names it would have had
// without the frame. Generated as before where a GL will not create a texture
// on its first bind, or has the name in use.
#define FRAME_TEXTURE 0xFFFFFFFEu

// Mesa 22, like Mali, hands out one past the highest name in use; Mesa keeps
// ~0 for itself and goes on from 1, Mali gives ~0 out. After the frame's
// name a title on Mali was given ~0 (0xffffffff), which apkenv takes for "no
// framebuffer": Temple Run 2 drew nothing under hwgl. Where the GL gives ~0
// next, the frame takes that name too, and the title's names start at 1.
static GLuint frame_texture(void)
{
    GLuint t = FRAME_TEXTURE;
    if (!gl.is_tex(t)) {
        gl.bind_tex(GL_TEXTURE_2D, t);
        if (gl.is_tex(t)) {
            GLuint after = 0;
            gl.gen_tex(1, &after);
            if (after != 0xFFFFFFFFu && after)
                gl.del_tex(1, &after);
            return t;
        }
    }
    gl.gen_tex(1, &t);
    return t;
}

// Called by the SDL shim after a GL mode-set. Returns 1 when the title now
// draws into a w x h framebuffer of its own, 0 when it draws to the card.
int pdk_gl_begin(int w, int h);
int pdk_gl_begin(int w, int h)
{
    if (getenv("PDK_GL_NO_OFFSCREEN") || w <= 0 || h <= 0 || w > 4096 || h > 4096)
        return 0;
    if (!load_gl()) {
        fprintf(stderr, "[gles-shim] offscreen frame: GL entry points missing\n");
        return 0;
    }
    void *ctx = eglGetCurrentContext();
    if (!ctx)
        return 0;
    // The same context, unless it was destroyed and a new one took its
    // handle (a driver can give a freed context's address to the next one):
    // then the frame's texture is not there and the frame is made anew.
    if (off_active && ctx == off_ctx && w == off_w && h == off_h && gl.is_tex(off_tex)) {
        gl.bind_fb(GL_FRAMEBUFFER_OES, off_fb);
        gl.viewport(0, 0, w, h);
        return 1;
    }
    // Its objects went with the old context: no names to delete in this one.
    if (off_active && ctx == off_ctx && gl.is_tex && !gl.is_tex(off_tex))
        off_ctx = NULL;
    off_release();
    if (!has_extension("GL_OES_framebuffer_object") || !has_extension("GL_OES_draw_texture")) {
        fprintf(stderr, "[gles-shim] offscreen frame: no OES_framebuffer_object or OES_draw_texture\n");
        return 0;
    }

    GLint saved_tex = 0;
    gl.getiv(GL_TEXTURE_BINDING_2D, &saved_tex);
    off_tex = frame_texture();
    gl.bind_tex(GL_TEXTURE_2D, off_tex);
    gl.tex_image(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    gl.tex_parami(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.tex_parami(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.tex_parami(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.tex_parami(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    const GLint crop[4] = { 0, 0, w, h };
    gl.tex_paramiv(GL_TEXTURE_2D, GL_TEXTURE_CROP_RECT_OES, crop);
    gl.bind_tex(GL_TEXTURE_2D, (GLuint)saved_tex);

    const int packed = has_extension("GL_OES_packed_depth_stencil");
    gl.gen_rb(1, &off_depth);
    gl.bind_rb(GL_RENDERBUFFER_OES, off_depth);
    gl.rb_storage(GL_RENDERBUFFER_OES, packed ? GL_DEPTH24_STENCIL8_OES : GL_DEPTH_COMPONENT16_OES, w, h);
    gl.bind_rb(GL_RENDERBUFFER_OES, 0);

    gl.gen_fb(1, &off_fb);
    gl.bind_fb(GL_FRAMEBUFFER_OES, off_fb);
    gl.fb_tex(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_TEXTURE_2D, off_tex, 0);
    gl.fb_rb(GL_FRAMEBUFFER_OES, GL_DEPTH_ATTACHMENT_OES, GL_RENDERBUFFER_OES, off_depth);
    if (packed)
        gl.fb_rb(GL_FRAMEBUFFER_OES, GL_STENCIL_ATTACHMENT_OES, GL_RENDERBUFFER_OES, off_depth);
    const GLenum st = gl.status(GL_FRAMEBUFFER_OES);
    off_ctx = ctx;
    if (st != GL_FRAMEBUFFER_COMPLETE_OES) {
        fprintf(stderr, "[gles-shim] offscreen frame %dx%d incomplete (0x%x), drawing to the card\n", w, h, st);
        gl.bind_fb(GL_FRAMEBUFFER_OES, 0);
        off_release();
        return 0;
    }
    off_w = w;
    off_h = h;
    off_active = 1;
    gl.viewport(0, 0, w, h);    // the default viewport is the card's size
    gl.clear(GL_COLOR_BUFFER_BIT);
    if (verbose())
        fprintf(stderr, "[gles-shim] offscreen frame %dx%d (fb %u, %s)\n", w, h, off_fb,
                packed ? "depth24+stencil8" : "depth16");
    return 1;
}

// Draw the frame turned a quarter (its top at the drawable's right) as a
// textured quad: glDrawTexiOES cannot turn. The texture state, the caps and the
// framebuffer binding are the caller's; this saves and restores the rest it
// touches: matrices, client arrays and their pointers, the array buffer.
#define GL_FLOAT                     0x1406
#define GL_TRIANGLE_STRIP            0x0005
#define GL_MATRIX_MODE               0x0BA0
#define GL_MODELVIEW                 0x1700
#define GL_PROJECTION                0x1701
#define GL_TEXTURE                   0x1702
#define GL_VERTEX_ARRAY              0x8074
#define GL_NORMAL_ARRAY              0x8075
#define GL_COLOR_ARRAY               0x8076
#define GL_TEXTURE_COORD_ARRAY       0x8078
#define GL_POINT_SIZE_ARRAY_OES      0x8B9C
#define GL_CLIENT_ACTIVE_TEXTURE     0x84E1
#define GL_ARRAY_BUFFER              0x8892
#define GL_ARRAY_BUFFER_BINDING      0x8894
#define GL_VERTEX_ARRAY_BUFFER_BINDING        0x8896
#define GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING 0x889A
#define GL_VERTEX_ARRAY_SIZE         0x807A
#define GL_VERTEX_ARRAY_TYPE         0x807B
#define GL_VERTEX_ARRAY_STRIDE       0x807C
#define GL_VERTEX_ARRAY_POINTER      0x808E
#define GL_TEXTURE_COORD_ARRAY_SIZE  0x8088
#define GL_TEXTURE_COORD_ARRAY_TYPE  0x8089
#define GL_TEXTURE_COORD_ARRAY_STRIDE 0x808A
#define GL_TEXTURE_COORD_ARRAY_POINTER 0x8092
#define GL_LIGHTING                  0x0B50

static struct {
    void (*matrix_mode)(GLenum);
    void (*push)(void);
    void (*pop)(void);
    void (*identity)(void);
    void (*client_active)(GLenum);
    void (*enable_cs)(GLenum);
    void (*disable_cs)(GLenum);
    void (*bind_buffer)(GLenum, GLuint);
    void (*vertex_ptr)(GLint, GLenum, GLsizei, const void *);
    void (*texcoord_ptr)(GLint, GLenum, GLsizei, const void *);
    void (*get_pointer)(GLenum, void **);
    void (*draw_arrays)(GLenum, GLint, GLsizei);
} q;

static int load_quad(void)
{
    NEXT(q.matrix_mode, "glMatrixMode");
    NEXT(q.push, "glPushMatrix");
    NEXT(q.pop, "glPopMatrix");
    NEXT(q.identity, "glLoadIdentity");
    NEXT(q.client_active, "glClientActiveTexture");
    NEXT(q.enable_cs, "glEnableClientState");
    NEXT(q.disable_cs, "glDisableClientState");
    NEXT(q.bind_buffer, "glBindBuffer");
    NEXT(q.vertex_ptr, "glVertexPointer");
    NEXT(q.texcoord_ptr, "glTexCoordPointer");
    NEXT(q.get_pointer, "glGetPointerv");
    NEXT(q.draw_arrays, "glDrawArrays");
    return q.matrix_mode && q.push && q.pop && q.identity && q.client_active && q.enable_cs &&
           q.disable_cs && q.bind_buffer && q.vertex_ptr && q.texcoord_ptr && q.get_pointer &&
           q.draw_arrays;
}

static void draw_turned(int dw, int dh)
{
    if (!load_quad())
        return;
    // the rectangle in normalised device coordinates
    const float x0 = 2.0f * (float)off_rect.x / (float)dw - 1.0f;
    const float x1 = 2.0f * (float)(off_rect.x + off_rect.w) / (float)dw - 1.0f;
    const float y0 = 2.0f * (float)off_rect.y / (float)dh - 1.0f;
    const float y1 = 2.0f * (float)(off_rect.y + off_rect.h) / (float)dh - 1.0f;
    // frame top (v = 1) at the right edge, frame left (u = 0) at the top
    const float vert[8] = { x0, y0, x1, y0, x0, y1, x1, y1 };
    // drawable bottom left, bottom right, top left, top right: the frame's
    // bottom right, top right, bottom left, top left (texture v runs up).
    // Turned the other way, its top at the drawable's left: the frame's top
    // left, bottom left, top right, bottom right.
    static const float uv_right[8] = { 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };
    static const float uv_left[8] = { 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f };
    const float *uv = off_rect.rotated == PRESENT_TOP_LEFT ? uv_left : uv_right;

    GLint mode = GL_MODELVIEW, client = GL_TEXTURE0, abuf = 0;
    gl.getiv(GL_MATRIX_MODE, &mode);
    gl.getiv(GL_CLIENT_ACTIVE_TEXTURE, &client);
    gl.getiv(GL_ARRAY_BUFFER_BINDING, &abuf);
    static const GLenum mats[3] = { GL_PROJECTION, GL_MODELVIEW, GL_TEXTURE };
    for (int i = 0; i < 3; i++) {
        q.matrix_mode(mats[i]);
        q.push();
        q.identity();
    }
    q.client_active(GL_TEXTURE0);
    static const GLenum arrays[] = { GL_VERTEX_ARRAY, GL_NORMAL_ARRAY, GL_COLOR_ARRAY,
                                     GL_TEXTURE_COORD_ARRAY, GL_POINT_SIZE_ARRAY_OES };
    unsigned char on[sizeof(arrays) / sizeof(arrays[0])];
    for (size_t i = 0; i < sizeof(arrays) / sizeof(arrays[0]); i++)
        on[i] = gl.is_enabled(arrays[i]);
    GLint vsize = 4, vtype = GL_FLOAT, vstride = 0, vbuf = 0, tsize = 4, ttype = GL_FLOAT,
          tstride = 0, tbuf = 0;
    void *vptr = NULL, *tptr = NULL;
    gl.getiv(GL_VERTEX_ARRAY_SIZE, &vsize);
    gl.getiv(GL_VERTEX_ARRAY_TYPE, &vtype);
    gl.getiv(GL_VERTEX_ARRAY_STRIDE, &vstride);
    gl.getiv(GL_VERTEX_ARRAY_BUFFER_BINDING, &vbuf);
    q.get_pointer(GL_VERTEX_ARRAY_POINTER, &vptr);
    gl.getiv(GL_TEXTURE_COORD_ARRAY_SIZE, &tsize);
    gl.getiv(GL_TEXTURE_COORD_ARRAY_TYPE, &ttype);
    gl.getiv(GL_TEXTURE_COORD_ARRAY_STRIDE, &tstride);
    gl.getiv(GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING, &tbuf);
    q.get_pointer(GL_TEXTURE_COORD_ARRAY_POINTER, &tptr);
    const unsigned char lit = gl.is_enabled(GL_LIGHTING);
    if (lit) gl.disable(GL_LIGHTING);

    q.bind_buffer(GL_ARRAY_BUFFER, 0);
    for (size_t i = 0; i < sizeof(arrays) / sizeof(arrays[0]); i++)
        if (on[i]) q.disable_cs(arrays[i]);
    q.enable_cs(GL_VERTEX_ARRAY);
    q.enable_cs(GL_TEXTURE_COORD_ARRAY);
    q.vertex_ptr(2, GL_FLOAT, 0, vert);
    q.texcoord_ptr(2, GL_FLOAT, 0, uv);
    q.draw_arrays(GL_TRIANGLE_STRIP, 0, 4);

    q.bind_buffer(GL_ARRAY_BUFFER, (GLuint)vbuf);
    q.vertex_ptr(vsize, (GLenum)vtype, vstride, vptr);
    q.bind_buffer(GL_ARRAY_BUFFER, (GLuint)tbuf);
    q.texcoord_ptr(tsize, (GLenum)ttype, tstride, tptr);
    q.bind_buffer(GL_ARRAY_BUFFER, (GLuint)abuf);
    q.disable_cs(GL_VERTEX_ARRAY);
    q.disable_cs(GL_TEXTURE_COORD_ARRAY);
    for (size_t i = 0; i < sizeof(arrays) / sizeof(arrays[0]); i++)
        if (on[i]) q.enable_cs(arrays[i]);
    q.client_active((GLenum)client);
    if (lit) gl.enable(GL_LIGHTING);
    for (int i = 2; i >= 0; i--) {
        q.matrix_mode(mats[i]);
        q.pop();
    }
    q.matrix_mode((GLenum)mode);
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
void pdk_gl_present(void);
void pdk_gl_present(void)
{
    if (!off_active || off_ctx != eglGetCurrentContext())
        return;
    int dw = 0, dh = 0;
    if (!drawable_size(&dw, &dh) || present_fit_hint(off_w, off_h, dw, dh, !getenv("PDK_GL_NO_ROTATE"),
                                                           title_orientation(), &off_rect) < 0)
        return;
    off_dh = dh;

    // everything below is put back as it was: the title knows nothing of this
    static const GLenum caps[] = { 0x0BE2 /* BLEND */, 0x0BC0 /* ALPHA_TEST */,
        0x0B71 /* DEPTH_TEST */, 0x0B90 /* STENCIL_TEST */, 0x0C11 /* SCISSOR_TEST */,
        0x0B60 /* FOG */, 0x0BF2 /* COLOR_LOGIC_OP */, 0x809E /* SAMPLE_ALPHA_TO_COVERAGE */,
        // Mesa draws glDrawTexiOES as a quad, which culling and user clip planes
        // still reach: Shrek Kart HD leaves CULL_FACE on and the card stayed black
        0x0B44 /* CULL_FACE */, 0x8037 /* POLYGON_OFFSET_FILL */,
        0x3000, 0x3001, 0x3002, 0x3003, 0x3004, 0x3005 /* CLIP_PLANE0..5 */ };
    unsigned char was[sizeof(caps) / sizeof(caps[0])];
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); i++) {
        was[i] = gl.is_enabled(caps[i]);
        if (was[i]) gl.disable(caps[i]);
    }
    GLint vp[4], active = GL_TEXTURE0, units = 1, mask[4];
    float cc[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    gl.getiv(GL_VIEWPORT, vp);
    gl.getiv(GL_ACTIVE_TEXTURE, &active);
    gl.getiv(GL_MAX_TEXTURE_UNITS, &units);
    gl.getiv(GL_COLOR_WRITEMASK, mask);
    if (gl.getfv) gl.getfv(GL_COLOR_CLEAR_VALUE, cc);
    if (units > 8) units = 8;
    unsigned char tex_on[8];
    GLint tex0 = 0, env0 = GL_REPLACE;
    static const GLenum combine[6] = { GL_COMBINE_RGB, GL_COMBINE_ALPHA, GL_SRC0_RGB,
                                       GL_SRC0_ALPHA, GL_OPERAND0_RGB, GL_OPERAND0_ALPHA };
    GLint combine0[6];
    float env_colour0[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    for (GLint u = 0; u < units; u++) {
        gl.active_tex(GL_TEXTURE0 + (GLenum)u);
        tex_on[u] = gl.is_enabled(GL_TEXTURE_2D);
        if (u == 0) {
            gl.getiv(GL_TEXTURE_BINDING_2D, &tex0);
            gl.get_tex_enviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &env0);
            for (int i = 0; i < 6; i++)
                gl.get_tex_enviv(GL_TEXTURE_ENV, combine[i], &combine0[i]);
            if (gl.get_tex_envfv) gl.get_tex_envfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, env_colour0);
            if (!tex_on[u]) gl.enable(GL_TEXTURE_2D);
        } else if (tex_on[u]) {
            gl.disable(GL_TEXTURE_2D);
        }
    }
    gl.active_tex(GL_TEXTURE0);
    // Put back what is bound, not the frame: a title may present with a
    // framebuffer of its own bound and draw on into it. apkenv does: its blit
    // into the frame ends with its portrait FBO bound again, where the game
    // draws the next frame without binding anything. Where's My Water drew
    // into the frame instead, and apkenv blitted its FBO, never drawn, over it.
    GLint was_fb = 0;
    gl.getiv(GL_FRAMEBUFFER_BINDING_OES, &was_fb);

    // debugging aid: at the first four frames and the 60th, what is in the frame
    // and what reached the card (a menu may present only a few)
    static unsigned presented;
    const int probe = verbose() && (++presented <= 4 || presented == 60);
    void (*readpx)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *) = NULL;
    GLenum (*geterr)(void) = NULL;
    if (probe) {
        NEXT(readpx, "glReadPixels");
        NEXT(geterr, "glGetError");
        unsigned char px[4] = { 0, 0, 0, 0 };
        if (geterr) while (geterr()) {}
        if (readpx) readpx(off_w / 2, off_h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        GLint bound = -1;
        gl.getiv(GL_FRAMEBUFFER_BINDING_OES, &bound);
        fprintf(stderr, "[gles-shim] frame %u: bound fb %d (ours %u), centre of frame %u,%u,%u,%u\n", presented,
                bound, off_fb, px[0], px[1], px[2], px[3]);
    }

    gl.bind_fb(GL_FRAMEBUFFER_OES, 0);
    gl.viewport(0, 0, dw, dh);
    gl.color_mask(1, 1, 1, 1);
    gl.clear_color(0.0f, 0.0f, 0.0f, 1.0f);
    gl.clear(GL_COLOR_BUFFER_BIT);
    // The card must come out opaque: the compositor shows a title's alpha
    // through it. Masking alpha writes off is not enough. The window is XRGB,
    // and llvmpipe stores each drawn fragment's alpha in the X byte whatever the
    // mask says, which the compositor then reads as alpha: Quell and Slice It
    // HD leave alpha 0 in their frames and came out as a black card, every
    // pixel of the picture right underneath. So the frame gives the colour and
    // the texture environment's constant gives the alpha (not the primary
    // colour: Mesa's glDrawTexiOES can read a current colour glColor4f has
    // not yet reached).
    gl.bind_tex(GL_TEXTURE_2D, off_tex);
    gl.tex_envi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    gl.tex_envi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_REPLACE);
    gl.tex_envi(GL_TEXTURE_ENV, GL_SRC0_RGB, GL_TEXTURE);
    gl.tex_envi(GL_TEXTURE_ENV, GL_OPERAND0_RGB, GL_SRC_COLOR);
    gl.tex_envi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_REPLACE);
    gl.tex_envi(GL_TEXTURE_ENV, GL_SRC0_ALPHA, GL_CONSTANT);
    gl.tex_envi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA, GL_SRC_ALPHA);
    static const float opaque[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    if (gl.tex_envfv) gl.tex_envfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, opaque);
    if (off_rect.rotated)
        draw_turned(dw, dh);
    else
        gl.draw_tex(off_rect.x, off_rect.y, 0, off_rect.w, off_rect.h);
    if (probe) {
        const GLenum e = geterr ? geterr() : 0;
        unsigned char px[4] = { 0, 0, 0, 0 };
        if (readpx) readpx(dw / 2, dh / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        fprintf(stderr, "[gles-shim] frame %u: drew %dx%d at %d,%d size %dx%d on %dx%d, error 0x%x, "
                "centre of card %u,%u,%u,%u\n", presented, off_w, off_h, off_rect.x, off_rect.y, off_rect.w,
                off_rect.h, dw, dh, e, px[0], px[1], px[2], px[3]);
    }

    gl.bind_fb(GL_FRAMEBUFFER_OES, (GLuint)was_fb);
    for (int i = 0; i < 6; i++)
        gl.tex_envi(GL_TEXTURE_ENV, combine[i], combine0[i]);
    gl.tex_envi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, env0);
    if (gl.tex_envfv) gl.tex_envfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, env_colour0);
    gl.bind_tex(GL_TEXTURE_2D, (GLuint)tex0);
    for (GLint u = 0; u < units; u++) {
        gl.active_tex(GL_TEXTURE0 + (GLenum)u);
        if (tex_on[u]) gl.enable(GL_TEXTURE_2D); else gl.disable(GL_TEXTURE_2D);
    }
    gl.active_tex((GLenum)active);
    gl.clear_color(cc[0], cc[1], cc[2], cc[3]);
    gl.color_mask((unsigned char)mask[0], (unsigned char)mask[1], (unsigned char)mask[2],
                  (unsigned char)mask[3]);
    gl.viewport(vp[0], vp[1], vp[2], vp[3]);
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); i++)
        if (was[i]) gl.enable(caps[i]);
}

// A touch at window point (wx, wy) in the title's frame, for the SDL shim.
// Returns 1 with *fx, *fy set while the frame is presented, 0 otherwise.
int pdk_gl_map_point(int wx, int wy, int *fx, int *fy);
int pdk_gl_map_point(int wx, int wy, int *fx, int *fy)
{
    if (!off_active || off_dh <= 0)
        return 0;
    return present_map_point(&off_rect, off_w, off_h, off_dh, wx, wy, fx, fy) >= 0;
}

// How the frame is turned on the card while presented: 0, PRESENT_TOP_RIGHT or
// PRESENT_TOP_LEFT. For the SDL shim, which turns drags and the
// accelerometer with it.
int pdk_gl_frame_turn(void);
int pdk_gl_frame_turn(void)
{
    return off_active ? off_rect.rotated : 0;
}

// The title's framebuffer 0 is ours.
void glBindFramebufferOES(GLenum target, GLuint fb)
{
    static void (*fn)(GLenum, GLuint);
    if (!fn) fn = (void (*)(GLenum, GLuint))resolve("glBindFramebufferOES", "glBindFramebuffer");
    if (!fn) return;
    fn(target, (fb == 0 && off_active) ? off_fb : fb);
}

// A title that takes glBindFramebufferOES from eglGetProcAddress gets ours too,
// as it would have by linking it. apkenv takes every OES function that way, so
// its own blit to framebuffer 0 (Where's My Water draws into a portrait FBO of
// apkenv's, then blits it turned) went to the window past the frame: it never
// came out upright, the viewport was scaled to the card as if no frame were
// there, and taps missed. The other names are libEGL's: only this one differs
// from Mesa's, and a GLES 2 title's core names must stay with libgles2frame.
void *eglGetProcAddress(const char *name)
{
    if (name && strcmp(name, "glBindFramebufferOES") == 0) {
        void (*own)(GLenum, GLuint) = glBindFramebufferOES;
        void *p;
        memcpy(&p, &own, sizeof(p));
        return p;
    }
    return real_proc(name);
}

void glGetIntegerv(GLenum pname, GLint *params)
{
    static void (*fn)(GLenum, GLint *);
    if (!fn) fn = (void (*)(GLenum, GLint *))dlsym(RTLD_NEXT, "glGetIntegerv");
    if (!fn) return;
    fn(pname, params);
    if (pname == GL_FRAMEBUFFER_BINDING_OES && off_active && params && (GLuint)*params == off_fb)
        *params = 0;
}

// The frame's size on the card, for scaling relative motion. 1 while presented.
int pdk_gl_frame_size(int *w, int *h);
int pdk_gl_frame_size(int *w, int *h)
{
    if (!off_active || off_rect.w <= 0 || off_rect.h <= 0)
        return 0;
    if (w) *w = off_rect.w;
    if (h) *h = off_rect.h;
    return 1;
}
