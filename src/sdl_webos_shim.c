// sdl_webos_shim - the Palm-specific parts of webOS SDL 1.2, on top of sdl12-compat.
//
// Legacy PDK apps link libSDL-1.2.so.0 and expect Palm's additions on top of stock
// SDL 1.2: the SDL_GLES_* entry points, the SDL_OPENGLES video flags, and the
// SDL_WebOsHook* family (which libpdl also calls).
//
// This builds AS libSDL-1.2.so.0. The real sdl12-compat is renamed to
// libSDL12compat.so.0 (patchelf --set-soname) and listed as our NEEDED, so every
// stock SDL_* symbol still resolves through the dependency graph - we only have to
// define the extras plus the few calls we intercept.

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>
#include "present_geom.h"
#include "palm_glattr.h"
#include "accel.h"
#include "card_fullscreen.h"
#include "swframe.h"

#define SDL_OPENGL      0x00000002
#define SDL_OPENGLES     0x00000040   // Palm addition
#define SDL_OPENGLESBLIT 0x00000048   // Palm addition (implies OPENGLES)
#define SDL_FULLSCREEN   0x80000000

// Public SDL 1.2 surface head. sdl12-compat keeps this layout for ABI reasons, so
// the first fields can be read and adjusted safely.
typedef struct SDL_Surface {
    uint32_t  flags;        // 0x00
    void     *format;       // 0x04
    int       w, h;         // 0x08, 0x0c
    uint16_t  pitch;        // 0x10
    void     *pixels;       // 0x14
    int       offset;       // 0x18
    void     *hwdata;       // 0x1c (sdl12-compat: its SDL2 surface)
    struct { int16_t x, y; uint16_t w, h; } clip_rect;  // 0x20
} SDL_Surface;

// SDL 1.2's public pixel format and palette, which sdl12-compat keeps as well.
typedef struct SDL_Color { uint8_t r, g, b, unused; } SDL_Color;
typedef struct SDL_Palette { int ncolors; SDL_Color *colors; } SDL_Palette;
typedef struct SDL_PixelFormat {
    SDL_Palette *palette;
    uint8_t  BitsPerPixel, BytesPerPixel;
    uint8_t  Rloss, Gloss, Bloss, Aloss;
    uint8_t  Rshift, Gshift, Bshift, Ashift;
    uint32_t Rmask, Gmask, Bmask, Amask;
    uint32_t colorkey;
    uint8_t  alpha;
} SDL_PixelFormat;

#define SDL_LOGPAL       0x01
#define SDL_PHYSPAL      0x02
#define SDL_SRCCOLORKEY  0x00001000
#define SDL_RLEACCELOK   0x00002000
#define SDL_SRCALPHA     0x00010000

// sdl12-compat's own calls, found past this library rather than by name. By
// name a call binds to the first object in the global scope that has it, and
// SDL2, which this library dlopen()s RTLD_GLOBAL, has all four. A title that
// links SDL 1.2 has sdl12-compat there first; one that dlopen()s it, as
// KOReader's luajit does (RTLD_LOCAL), has only SDL2 there, and was handed
// SDL2's surface for its screen: 0 bits where SDL 1.2 keeps its depth.
static void *sdl12_sym(void **cache, const char *name)
{
    void *p = __atomic_load_n(cache, __ATOMIC_ACQUIRE);
    if (!p) {
        p = dlsym(RTLD_NEXT, name);
        if (p)
            __atomic_store_n(cache, p, __ATOMIC_RELEASE);
    }
    return p;
}

static SDL_Surface *sdl12_create_surface(int w, int h, int bpp, uint32_t r, uint32_t g, uint32_t b)
{
    static void *cache;
    void *p = sdl12_sym(&cache, "SDL_CreateRGBSurface");
    SDL_Surface *(*fn)(uint32_t, int, int, int, uint32_t, uint32_t, uint32_t, uint32_t);
    memcpy(&fn, &p, sizeof(fn));
    return fn ? fn(0, w, h, bpp, r, g, b, 0) : NULL;
}

static void sdl12_free_surface(SDL_Surface *s)
{
    static void *cache;
    void *p = sdl12_sym(&cache, "SDL_FreeSurface");
    void (*fn)(SDL_Surface *);
    memcpy(&fn, &p, sizeof(fn));
    if (fn)
        fn(s);
}

static SDL_Surface *sdl12_convert_surface(SDL_Surface *s, const SDL_PixelFormat *fmt, uint32_t flags)
{
    static void *cache;
    void *p = sdl12_sym(&cache, "SDL_ConvertSurface");
    SDL_Surface *(*fn)(SDL_Surface *, const SDL_PixelFormat *, uint32_t);
    memcpy(&fn, &p, sizeof(fn));
    return fn ? fn(s, fmt, flags) : NULL;
}

typedef SDL_Surface *(*setvideomode_fn)(int, int, int, uint32_t);

// defined further down; used by SDL_SetVideoMode to resolve "native resolution"
int SDL_WebOsHookGetDisplayRect(int *x, int *y, int *w, int *h);

// defined further down; a software title's frame is put on the card through the
// first, and a screen drawn after a GL mode gets its mode again through the second
void SDL_GL_SwapBuffers(void);
SDL_Surface *SDL_SetVideoMode(int w, int h, int bpp, uint32_t flags);

// defined with the mouse handling further down; used by the event wrappers to put
// event coordinates back into the game's own space
static int scale_mouse(int *x, int *y);

// defined with the orientation hooks further down: how the GL frame is turned
static int frame_turn(void);

static int   s_orientation    = 0;
static int   s_gestures       = 1;
static int   s_screen_timeout = 1;
static int   s_banner_msgs    = 1;
static int   s_compass        = 0;
static int   s_pause_ui       = 0;

// The mode the game last asked for. Mouse coordinates arrive from sdl12-compat in
// window pixels and have to be mapped back into this space; see scale_mouse().
// Only a GL title's: sdl12-compat scales a software surface itself, and maps
// the pointer into it.
extern int pdkshim_mode_w, pdkshim_mode_h, pdkshim_mode_gl;  // the tests read them
int pdkshim_mode_w;
int pdkshim_mode_h;
int pdkshim_mode_gl;

// Which GLES shim draws a GL title's frame: GLES 1's (libGLES_CM, pdk_gl_*) or,
// for a GLES 2 title, libgles2frame's (pdk_gl2_*), in bit 0. Set at each GL
// mode-set, and when a frame is begun after it (late_begin), with a count above
// that bit so that what was looked up for the frame before is looked up again.
static int s_frame_state;

static int frame_state(void)
{
    return __atomic_load_n(&s_frame_state, __ATOMIC_ACQUIRE);
}

static int frame_family(void)
{
    return frame_state() & 1;
}

static void set_frame_family(int gl2)
{
    __atomic_store_n(&s_frame_state, ((frame_state() >> 1) + 1) << 1 | (gl2 ? 1 : 0),
                     __ATOMIC_RELEASE);
}

// A GL mode-set whose frame waits for the GLES 1 shim (see late_begin): the
// size asked for, the surface given, and how many swaps it has been looked for.
static int s_late_w, s_late_h, s_late_swaps;
static struct SDL_Surface *s_late_surface;

// The GLES 1 shim (our libGLES_CM.so) when it is loaded, or NULL. A title that
// gets its GL through a library it dlopens without RTLD_GLOBAL has the shim
// loaded but outside the global scope, where RTLD_DEFAULT does not look:
// Xash3D's renderer, whose frame was never begun nor its touches mapped.
static void *gles1_handle(void)
{
    static void *shim;          // once found it stays: nothing unloads it
    if (!shim)
        shim = dlopen("libGLES_CM.so", RTLD_LAZY | RTLD_NOLOAD);
    return shim;
}

// A symbol of the GLES 1 shim, wherever it was loaded, or NULL. Its own first,
// so that a frame is begun, presented and mapped by the one library.
static void *gles1_sym(const char *name)
{
    void *p = gles1_handle() ? dlsym(gles1_handle(), name) : NULL;
    return p ? p : dlsym(RTLD_DEFAULT, name);
}

// That shim's function `what` (begin, present, map_point, frame_size), or NULL.
static void *frame_fn(const char *what)
{
    char name[32];
    snprintf(name, sizeof(name), "%s%s", frame_family() ? "pdk_gl2_" : "pdk_gl_", what);
    return frame_family() ? dlsym(RTLD_DEFAULT, name) : gles1_sym(name);
}

static void (*s_resize_cb)(int, int);
static void (*s_activate_cb)(int);
static void (*s_paused_cb)(int);

static int verbose(void)
{
    static int v = -1;
    if (v < 0) v = getenv("PDK_SHIM_DEBUG") ? 1 : 0;
    return v;
}


// How many input lines to trace before going quiet. A game polls every frame, so
// this has to be bounded, but 40 is not enough to catch "the button I pressed" in
// a long session - PDK_TRACE_MAX raises it.
static int trace_max(void)
{
    static int v = -1;
    if (v < 0) {
        const char *s = getenv("PDK_TRACE_MAX");
        v = s ? atoi(s) : 40;
        if (v < 0) v = 0;
    }
    return v;
}

#define TRACE(...) do { if (verbose()) { \
    fprintf(stderr, "[sdlshim] " __VA_ARGS__); fputc('\n', stderr); } } while (0)

// ---------------------------------------------------------------- SDL_GLES_*
//
// On webOS these were a separate GLES-specific loader. sdl12-compat's SDL_GL_*
// already drives EGL/GLES underneath, so forward straight to it.

int SDL_GLES_LoadLibrary(const char *path)
{
    static void *cache;
    TRACE("SDL_GLES_LoadLibrary(%s)", path ? path : "(default)");
    void *p = sdl12_sym(&cache, "SDL_GL_LoadLibrary");
    int (*fn)(const char *);
    memcpy(&fn, &p, sizeof(fn));
    return fn ? fn(path) : -1;
}

// Whether p is in the same object as q.
static int same_object(void *p, void *q)
{
    Dl_info a, b;
    return p && q && dladdr(p, &a) && dladdr(q, &b) && a.dli_fbase == b.dli_fbase;
}

// A title that takes its GL functions from SDL_GL_GetProcAddress (Xash3D) gets
// the GL library's own, past the GLES shims a title linking them gets: no
// viewport scaling, no frame of its own. It gets the shims' wrappers here
// instead, the GLES 1 shim's first, as a title linking libGLES_CM would.
// Only those: any other name is SDL's to give. The SDL_GLES_ name calls this
// one, not the exported one, which by name could be SDL2's (see sdl12_sym).
static void *gl_proc_address(const char *proc)
{
    static void *(*real)(const char *);
    if (!real) {
        void *sym = dlsym(RTLD_NEXT, "SDL_GL_GetProcAddress");
        memcpy(&real, &sym, sizeof(real));
    }
    if (proc && strncmp(proc, "gl", 2) == 0) {
        void *gl1 = gles1_sym("pdk_gl_present");
        void *p = gles1_handle() ? dlsym(gles1_handle(), proc) : NULL;
        if (same_object(p, gl1))
            return p;
        p = dlsym(RTLD_DEFAULT, proc);
        if (same_object(p, gl1) || same_object(p, dlsym(RTLD_DEFAULT, "pdk_gl2_present")))
            return p;
    }
    return real ? real(proc) : NULL;
}

void *SDL_GL_GetProcAddress(const char *proc)
{
    return gl_proc_address(proc);
}

void *SDL_GLES_GetProcAddress(const char *proc)
{
    return gl_proc_address(proc);
}

// ---------------------------------------------------------- SDL_GL_*Attribute
//
// Palm's SDL numbered the GL attributes past 15 its own way (palm_glattr.h). Glu's
// engine (Glyder 2, Super KO Boxing 2, Bug Village) asks for SDL_GL_CONTEXT_MAJOR_VERSION
// 1 and gives up on graphics when that fails, then crashes on the missing device.
// The context version is kept for request_gles_profile(); retained backing (what
// the card keeps between frames) has no equivalent and is only remembered.

static int s_gl_major;              // 0: the title did not say
static int s_gl_minor;
static int s_gl_retained_backing;

static int gl_set_attribute(int attr, int value)
{
    static int (*real)(int, int);
    if (!real) real = (int (*)(int, int))dlsym(RTLD_NEXT, "SDL_GL_SetAttribute");

    switch (attr) {
    case PALM_GL_CONTEXT_MAJOR_VERSION: s_gl_major = value; break;
    case PALM_GL_CONTEXT_MINOR_VERSION: s_gl_minor = value; break;
    case PALM_GL_RETAINED_BACKING:      s_gl_retained_backing = value; break;
    }
    int stock = palm_glattr_to_sdl12(attr);
    TRACE("SDL_GL_SetAttribute(%d, %d)%s", attr, value, stock < 0 ? " (Palm only)" : "");
    if (stock < 0)
        return 0;
    return real ? real(stock, value) : -1;
}

int SDL_GL_SetAttribute(int attr, int value)
{
    return gl_set_attribute(attr, value);
}

int SDL_GL_GetAttribute(int attr, int *value)
{
    static int (*real)(int, int *);
    if (!real) real = (int (*)(int, int *))dlsym(RTLD_NEXT, "SDL_GL_GetAttribute");

    int stock = palm_glattr_to_sdl12(attr);
    if (stock >= 0)
        return real ? real(stock, value) : -1;
    if (!value)
        return -1;
    switch (attr) {
    case PALM_GL_CONTEXT_MAJOR_VERSION: *value = s_gl_major; break;
    case PALM_GL_CONTEXT_MINOR_VERSION: *value = s_gl_minor; break;
    default:                            *value = s_gl_retained_backing; break;
    }
    return 0;
}

int SDL_GLES_SetAttribute(int attr, int value)
{
    return gl_set_attribute(attr, value);
}

// ------------------------------------------------------------ SDL_SetVideoMode
//
// Translate the Palm-only GLES flags into plain SDL_OPENGL. We define this symbol
// ourselves so it takes precedence over sdl12-compat's copy; the real one is reached
// via the extern declaration, which the linker binds to the NEEDED library.

// SDL2 attribute ids (SDL_GLattr) and profile bits. We reach past sdl12-compat to
// SDL2 directly because SDL 1.2 has no concept of a context profile.
#define SDL2_GL_CONTEXT_MAJOR_VERSION 17
#define SDL2_GL_CONTEXT_MINOR_VERSION 18
#define SDL2_GL_CONTEXT_PROFILE_MASK  21
#define SDL2_GL_CONTEXT_PROFILE_ES    0x0004

// PDK apps are GLES apps: their shaders are GLSL ES and use precision qualifiers
// ("varying highp vec3 ..."), which a desktop GL context rejects outright.
// sdl12-compat always asks SDL2 for desktop GL and exposes no override, so request
// an ES profile ourselves before the context gets created.
static void set_es_profile(int major)
{
    void *sdl2 = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
    if (!sdl2) { TRACE("no libSDL2 handle: %s", dlerror()); return; }

    int (*set_attr)(int, int) = (int (*)(int, int))dlsym(sdl2, "SDL_GL_SetAttribute");
    if (!set_attr) { TRACE("no SDL2 SDL_GL_SetAttribute"); return; }

    set_attr(SDL2_GL_CONTEXT_PROFILE_MASK, SDL2_GL_CONTEXT_PROFILE_ES);
    set_attr(SDL2_GL_CONTEXT_MAJOR_VERSION, major);
    set_attr(SDL2_GL_CONTEXT_MINOR_VERSION, major == 1 ? 1 : 0);
    TRACE("requested OpenGL ES %d.%d context", major, major == 1 ? 1 : 0);
}

static void request_gles_profile(void)
{
    if (getenv("PDK_NO_GLES"))          // escape hatch
        return;

    // GLES1 titles (the majority - they link libGLES_CM) need an ES 1.1 context,
    // GLES2 ones need 2.0. The version the title asked for, if it did; otherwise
    // detect via a GLES1-only entry point.
    int major = 2;
    const char *forced = getenv("PDK_GLES_VERSION");
    if (forced)
        major = atoi(forced);
    else if (s_gl_major == 1 || s_gl_major == 2)
        major = s_gl_major;
    else if (dlsym(RTLD_DEFAULT, "glOrthof"))
        major = 1;

    set_es_profile(major);
}

// A title that draws into a plain (software) surface needs GL as well: SDL2's
// Wayland backend makes every window an OpenGL one and loads the GL library for
// it, and sdl12-compat presents the surface through an SDL2 renderer. Left to
// itself SDL2 loads desktop GL, which the sysroot does not have, and every such
// title fails SDL_SetVideoMode with "EGL not initialized" (LuneCast, Commander
// Keen, ScummVM, Gemini Browser). With an ES 2.0 profile it loads GLES, and the
// opengles2 renderer draws the surface; SDL2's first choice, the desktop
// "opengl" renderer, crashes on the GLES library instead of failing, so the
// renderer is named. A renderer the owner chose in pdk.env is kept.
static void request_gles_renderer(void)
{
    if (getenv("PDK_NO_GLES"))
        return;
    set_es_profile(2);
    setenv("SDL_RENDER_DRIVER", "opengles2", 0);
    TRACE("software surface: OpenGL ES 2.0, renderer %s", getenv("SDL_RENDER_DRIVER"));
}

// What the title asked for, which is what it draws into once it has a frame of
// its own; a GL surface has no pixels, so only the size it reports changes.
static void own_size(SDL_Surface *s, int w, int h)
{
    s->w = w;
    s->h = h;
    s->clip_rect.x = 0;
    s->clip_rect.y = 0;
    s->clip_rect.w = (uint16_t)w;
    s->clip_rect.h = (uint16_t)h;
}

// A software title's landscape screen on an upright card. sdl12-compat scales
// a software surface into the window as it is, never turned: a TouchPad title's
// 1024x768 (Commander Keen, Jewels, ScummVM) or Anagramarama HD's 800x600 came
// out as a band across the middle of the card, a third of its height, while a
// GL title's frame is turned to fill it (present_fit). Such a title gets a GL
// window and the GLES 2 frame of a GL title instead, and draws into a surface
// of its own, which is put into that frame at each flip and turned with it. Its
// touches are mapped through the frame as a GL title's are. PDK_SW_NO_FRAME
// leaves it to sdl12-compat.
static SDL_Surface *s_sw;          // the title's screen while it has a frame
static uint8_t *s_sw_rgba;         // its pixels as the frame takes them
static int s_sw_refused;           // set while a mode-set is retried without one
static int s_sw_no_blank;          // set while a flip sets the mode it then draws
static unsigned s_sw_missed;       // flips that reached no frame

// The GL window's context, which the frame is drawn through. A title may flip
// from a thread other than the one that set the mode (the Remote Desktop
// Client draws and flips its screen from one of its own), and a GL context
// can be current on one thread at a time. So the context is not kept on any
// thread: each flip takes it on its own thread and lets it go again. Nothing
// else in a software title uses it; the title itself knows of no GL.
static void *s_sw_window, *s_sw_context;
static struct {
    void *(*cur_window)(void);
    void *(*cur_context)(void);
    int (*make_current)(void *, void *);
} sdl2_gl;

static int sdl2_gl_found(void)
{
    static int probed;
    if (!probed) {
        probed = 1;
        void *sdl2 = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
        void *sym;
        if (sdl2) {
            sym = dlsym(sdl2, "SDL_GL_GetCurrentWindow");
            memcpy(&sdl2_gl.cur_window, &sym, sizeof(sym));
            sym = dlsym(sdl2, "SDL_GL_GetCurrentContext");
            memcpy(&sdl2_gl.cur_context, &sym, sizeof(sym));
            sym = dlsym(sdl2, "SDL_GL_MakeCurrent");
            memcpy(&sdl2_gl.make_current, &sym, sizeof(sym));
        }
        if (!sdl2_gl.cur_window || !sdl2_gl.cur_context || !sdl2_gl.make_current)
            TRACE("no SDL2 GL context calls: a software frame is drawn only by the thread that set the mode");
    }
    return sdl2_gl.cur_window && sdl2_gl.cur_context && sdl2_gl.make_current;
}

// The frame's context on this thread, unless another thread has it: the
// upload then finds none, and the flip is not drawn.
static void sw_take(void)
{
    if (s_sw_context && sdl2_gl_found())
        (void)sdl2_gl.make_current(s_sw_window, s_sw_context);
}

// And let it go, so that another thread can take it.
static void sw_let_go(void)
{
    if (s_sw_context && sdl2_gl_found() && sdl2_gl.cur_context() == s_sw_context)
        (void)sdl2_gl.make_current(s_sw_window, NULL);
}

SDL_Surface *SDL_GetVideoSurface(void)
{
    if (s_sw)
        return s_sw;
    SDL_Surface *(*real)(void) = (SDL_Surface *(*)(void))dlsym(RTLD_NEXT, "SDL_GetVideoSurface");
    return real ? real() : NULL;
}

// A landscape screen on a portrait card, as above, or a portrait one on a
// landscape or square card: turned there as a GL title's frame is, as webOS
// turned a Pre title on the TouchPad (present_fit_hint), and on a square card
// when the title says it is held on its side.
static int sw_frame_wanted(int w, int h, int sw, int sh)
{
    const int differs = (w > h && sh > sw) || (h > w && sw >= sh);
    return !s_sw_refused && differs && sw > 0 && sh > 0 && !getenv("PDK_SW_NO_FRAME") &&
           !getenv("PDK_NO_GLES") && !getenv("PDK_GL_NO_ROTATE");
}

// A screen given out stays a valid surface after a new mode, as Palm's SDL
// kept its screen: PCSX ReARMed keeps the surface of its first, software mode
// through its GL probe (a second SetVideoMode) and clears its BIOS warning
// menu through it; freed here, SDL_LockSurface read freed memory. The last
// few are kept; past that the oldest goes.
#define SW_KEPT 4
struct sw_mode { int w, h, bpp; uint32_t flags; };
struct sw_kept { SDL_Surface *s; struct sw_mode mode; uint32_t sum; };
static struct sw_kept s_sw_kept[SW_KEPT];
static struct sw_mode s_sw_mode;   // the mode s_sw was asked for with

// what a screen holds, to tell whether a title drew into it after its mode
static uint32_t sw_sum(const SDL_Surface *s)
{
    uint32_t h = 2166136261u;
    const uint8_t *row = s->pixels;
    const size_t n = (size_t)s->w * (s->format ? ((const SDL_PixelFormat *)s->format)->BytesPerPixel : 4u);
    for (int y = 0; row && y < s->h; y++, row += s->pitch)
        for (size_t x = 0; x < n; x++)
            h = (h ^ row[x]) * 16777619u;
    return h;
}

static void sw_retire(SDL_Surface *s)
{
    if (s_sw_kept[0].s)
        sdl12_free_surface(s_sw_kept[0].s);
    memmove(&s_sw_kept[0], &s_sw_kept[1], sizeof(s_sw_kept) - sizeof(s_sw_kept[0]));
    s_sw_kept[SW_KEPT - 1] = (struct sw_kept){ s, s_sw_mode, sw_sum(s) };
}

static struct sw_kept *sw_kept(const SDL_Surface *s)
{
    for (int i = 0; s && i < SW_KEPT; i++)
        if (s_sw_kept[i].s == s)
            return &s_sw_kept[i];
    return NULL;
}

// The screen of the mode set last, and whether it is a GL one.
static SDL_Surface *s_screen;
static int s_screen_gl;

static void sw_release(void)
{
    if (s_sw)
        sw_retire(s_sw);
    free(s_sw_rgba);
    s_sw = NULL;
    s_sw_rgba = NULL;
}

// The title's screen: a plain surface of the depth it asked for, in the masks
// SDL 1.2 gave each depth.
static SDL_Surface *sw_screen(int w, int h, int bpp)
{
    uint32_t r = 0xFF0000, g = 0x00FF00, b = 0x0000FF;
    if (bpp == 8) {
        r = g = b = 0;
    } else if (bpp == 15) {
        r = 0x7C00; g = 0x03E0; b = 0x001F;
    } else if (bpp == 16) {
        r = 0xF800; g = 0x07E0; b = 0x001F;
    } else if (bpp != 24) {
        bpp = 32;
    }
    uint8_t *rgba = malloc((size_t)w * (size_t)h * 4u);
    SDL_Surface *s = rgba ? sdl12_create_surface(w, h, bpp, r, g, b) : NULL;
    if (!s || !s->pixels || !s->format || s->w != w || s->h != h) {
        if (s)
            sdl12_free_surface(s);
        free(rgba);
        return NULL;
    }
    s_sw_rgba = rgba;
    return s;
}

// The title's screen onto the card: into the frame, then the frame turned onto
// the card by the swap.
static void sw_present(void)
{
    static int (*upload)(const void *, int, int);
    if (!upload) {
        void *sym = dlsym(RTLD_DEFAULT, "pdk_gl2_upload");
        memcpy(&upload, &sym, sizeof(upload));
    }
    const SDL_Surface *s = s_sw;
    const SDL_PixelFormat *pf = s ? s->format : NULL;
    if (!pf)
        return;
    struct swframe_format f = {
        pf->BytesPerPixel, { pf->Rmask, pf->Gmask, pf->Bmask }, { pf->Rshift, pf->Gshift, pf->Bshift },
        NULL, 0
    };
    if (pf->BytesPerPixel == 1 && pf->palette && pf->palette->colors) {
        f.palette = (const uint8_t *)pf->palette->colors;
        f.ncolors = pf->palette->ncolors;
    }
    sw_take();
    if (!upload || swframe_rgba(&f, s->pixels, s->pitch, s->w, s->h, s_sw_rgba) < 0 ||
        !upload(s_sw_rgba, s->w, s->h)) {
        // no context to be had here (another thread is flipping): not drawn
        if (s_sw_missed++ == 0)
            TRACE("software frame: a flip reached no frame (%s)", upload ? "no context here" : "no libgles2frame");
        sw_let_go();
        return;
    }
    SDL_GL_SwapBuffers();
    sw_let_go();
}

// A flip of a screen given out for an earlier mode is a flip of the screen
// now, as with Palm's SDL, where the screen stayed one surface through every
// mode. PCSX ReARMed flips the screen of its first, software mode after
// setting a GL one for its menu (gl_screen is another variable): nothing came
// on the card. Returns 1 where it was such a screen.
static int flip_kept(SDL_Surface *s)
{
    struct sw_kept *k = sw_kept(s);
    if (!s || !k)
        return 0;
    if (!s_sw && s_screen_gl && sw_sum(s) != k->sum) {
        // Drawn into since its mode, under a GL mode: the title went back to
        // drawing in software without a mode-set (PCSX ReARMed after its GL
        // probe, gl_destroy() setting none), where Palm's SDL had it the one
        // screen. Its mode again, with this surface the screen.
        const struct sw_mode m = k->mode;
        s_sw_no_blank = 1;               // its own frame follows here at once
        (void)SDL_SetVideoMode(m.w, m.h, m.bpp, m.flags);
        s_sw_no_blank = 0;
        const SDL_PixelFormat *was = s->format, *now = s_sw ? s_sw->format : NULL;
        if (was && now && s_sw->w == s->w && s_sw->h == s->h && was->BytesPerPixel == now->BytesPerPixel &&
            was->Rmask == now->Rmask && was->Gmask == now->Gmask && was->Bmask == now->Bmask) {
            k = sw_kept(s);       // the mode-set kept no screen: still where it was
            if (k)
                k->s = NULL;
            sdl12_free_surface(s_sw);
            s_sw = s;
            s_screen = s;
            TRACE("a %dx%d screen drawn after a GL mode: its software mode again", s->w, s->h);
        }
    }
    if (s_sw) {
        sw_present();
    } else if (s_screen_gl) {
        SDL_GL_SwapBuffers();
    } else if (s_screen) {
        int (*real)(SDL_Surface *) = (int (*)(SDL_Surface *))dlsym(RTLD_NEXT, "SDL_Flip");
        if (real)
            (void)real(s_screen);
        card_fullscreen_presented();
    }
    return 1;
}

int SDL_Flip(SDL_Surface *s)
{
    if (s && s == s_sw) {
        sw_present();       // a swap: asks for full screen there
        return 0;
    }
    if (flip_kept(s))
        return 0;
    int (*real)(SDL_Surface *) = (int (*)(SDL_Surface *))dlsym(RTLD_NEXT, "SDL_Flip");
    const int r = real ? real(s) : -1;
    card_fullscreen_presented();
    return r;
}

void SDL_UpdateRect(SDL_Surface *s, int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    if (s && s == s_sw) {
        sw_present();
        return;
    }
    if (flip_kept(s))
        return;
    void (*real)(SDL_Surface *, int32_t, int32_t, uint32_t, uint32_t) =
        (void (*)(SDL_Surface *, int32_t, int32_t, uint32_t, uint32_t))dlsym(RTLD_NEXT, "SDL_UpdateRect");
    if (real)
        real(s, x, y, w, h);
    card_fullscreen_presented();
}

void SDL_UpdateRects(SDL_Surface *s, int n, void *rects)
{
    if (s && s == s_sw) {
        sw_present();
        return;
    }
    if (flip_kept(s))
        return;
    void (*real)(SDL_Surface *, int, void *) =
        (void (*)(SDL_Surface *, int, void *))dlsym(RTLD_NEXT, "SDL_UpdateRects");
    if (real)
        real(s, n, rects);
    card_fullscreen_presented();
}

// The screen has one palette here, the one its pixels are read through: a
// change to the physical one alone (palette cycling) is made to it, and shown
// at once, as sdl12-compat shows it on a screen of its own.
int SDL_SetPalette(SDL_Surface *s, int flags, const SDL_Color *colors, int first, int n)
{
    const int screen = s && s == s_sw;
    if (screen && (flags & SDL_PHYSPAL))
        flags |= SDL_LOGPAL;
    int (*real)(SDL_Surface *, int, const SDL_Color *, int, int) =
        (int (*)(SDL_Surface *, int, const SDL_Color *, int, int))dlsym(RTLD_NEXT, "SDL_SetPalette");
    const int r = real ? real(s, flags, colors, first, n) : 0;
    if (screen && (flags & SDL_PHYSPAL))
        sw_present();
    return r;
}

int SDL_SetColors(SDL_Surface *s, const SDL_Color *colors, int first, int n)
{
    if (s && s == s_sw)
        return SDL_SetPalette(s, SDL_LOGPAL | SDL_PHYSPAL, colors, first, n);
    int (*real)(SDL_Surface *, const SDL_Color *, int, int) =
        (int (*)(SDL_Surface *, const SDL_Color *, int, int))dlsym(RTLD_NEXT, "SDL_SetColors");
    return real ? real(s, colors, first, n) : 0;
}

// The screen's format is the title's surface's, not that of the GL window
// sdl12-compat has: what SDL_DisplayFormat converts to, as sdl12-compat does.
SDL_Surface *SDL_DisplayFormat(SDL_Surface *s)
{
    if (s_sw && s)
        return sdl12_convert_surface(s, s_sw->format,
                                  s->flags & (SDL_SRCCOLORKEY | SDL_SRCALPHA | SDL_RLEACCELOK));
    SDL_Surface *(*real)(SDL_Surface *) = (SDL_Surface *(*)(SDL_Surface *))dlsym(RTLD_NEXT, "SDL_DisplayFormat");
    return real ? real(s) : NULL;
}

// A GL screen has pixels, as on webOS: Palm's SDL pointed them into the
// framebuffer under the GL window, where what a title wrote was never seen.
// sdl12-compat leaves them NULL. Marmalade's loader (Worms) clears its
// splash surface there before the game draws with GL, and wrote through
// NULL. The buffer comes from SDL2's allocator: sdl12-compat frees the
// screen's pixels with SDL2's at the next mode-set and at quit. A title given
// a framebuffer of its own (own_size) is wider than the window its pitch was
// made for, and gets the pitch of its own width.
static void gl_screen_pixels(SDL_Surface *s)
{
    static void *(*sdl_calloc)(size_t, size_t);
    const SDL_PixelFormat *f = s->format;
    const unsigned row = f && s->w > 0 ? (unsigned)s->w * f->BytesPerPixel : 0;
    if (s->pixels || row > 0xffffu)        // a row too wide for SDL 1.2's pitch
        return;
    if (row > s->pitch)
        s->pitch = (uint16_t)row;
    if (!sdl_calloc) {
        void *sdl2 = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
        void *sym = sdl2 ? dlsym(sdl2, "SDL_calloc") : NULL;
        memcpy(&sdl_calloc, &sym, sizeof(sdl_calloc));
    }
    if (sdl_calloc)
        s->pixels = sdl_calloc((size_t)s->h, s->pitch);
    TRACE("  -> GL screen pixels: %u bytes at %p", (unsigned)s->h * s->pitch, s->pixels);
}

SDL_Surface *SDL_SetVideoMode(int w, int h, int bpp, uint32_t flags)
{
    // the card goes full screen once the mode's window is shown (card_fullscreen.c)
    card_fullscreen_mode_set();
    const int orig_w = w, orig_h = h, orig_bpp = bpp;
    const uint32_t orig_flags = flags;
    static setvideomode_fn real;
    if (!real) {
        real = (setvideomode_fn)dlsym(RTLD_NEXT, "SDL_SetVideoMode");
        if (!real) {
            fprintf(stderr, "[sdlshim] FATAL: no SDL_SetVideoMode behind us (%s)\n",
                    dlerror());
            return NULL;
        }
    }

    if (flags & (SDL_OPENGLES | SDL_OPENGLESBLIT)) {
        TRACE("SetVideoMode: mapping Palm GLES flags 0x%x -> SDL_OPENGL", flags);
        flags = (flags & ~(uint32_t)SDL_OPENGLESBLIT) | SDL_OPENGL;
    }
    if (flags & SDL_OPENGL)
        request_gles_profile();
    else
        request_gles_renderer();

    // A GL title that links our libGLES_CM draws into a framebuffer of exactly the
    // size it asks for (pdk_gl_begin, in the GLES shim), which is presented on the
    // card at one scale. It gets its own mode then, unclamped: Driver HD asks for
    // 1024x768, and given the clamped 720x1612 it falls back to a 320x480 layout
    // in one corner. The window itself is made fullscreen so it fills the card.
    // A GLES 2 title, which never loads libGLES_CM, gets the same from
    // libgles2frame (pdk_gl2_begin), which pdk-run preloads.
    int (*gl_begin)(int, int) = NULL, (*gl2_begin)(int, int) = NULL;
    if ((flags & SDL_OPENGL) && !getenv("PDK_GL_NO_OFFSCREEN")) {
        void *sym = gles1_sym("pdk_gl_begin");
        memcpy(&gl_begin, &sym, sizeof(gl_begin));
        sym = dlsym(RTLD_DEFAULT, "pdk_gl2_begin");
        memcpy(&gl2_begin, &sym, sizeof(gl2_begin));
        TRACE("SetVideoMode: GL frames: GLES 1 %s, GLES 2 %s", gl_begin ? "found" : "not loaded",
              gl2_begin ? "found" : "not loaded");
        if (!gl_begin)
            gl_begin = gl2_begin;
    }
    int asked_w, asked_h;
    int clamp_w = 0, clamp_h = 0;  // the panel, should an oversized mode fail
    int (*sw_begin)(int, int) = NULL;  // a software title's frame (see s_sw)

    {
        int sw = 0, sh = 0;
        SDL_WebOsHookGetDisplayRect(NULL, NULL, &sw, &sh);

        // On webOS, 0 width/height meant "give me the native resolution". Stock
        // SDL 1.2 has no such convention and sdl12-compat passes it through to
        // SDL2, which cannot create a 0x0 window - so resolve it here.
        // A software title made for one device gets that device's screen, as a GL
        // title does below: Hypnotoad asks for 0x0 and draws a Pre's 320x480 into
        // whatever it is given, so given the panel it filled one corner of it.
        if (w <= 0 || h <= 0) {
            w = sw;
            h = sh;
            if (!gl_begin)
                present_device_screen(getenv("PDK_DEVICES"), getenv("PDK_ART_SCREEN"), &w, &h);
            TRACE("SetVideoMode: native-resolution request -> %dx%d", w, h);
        }

        // Some titles then ask for a mode larger than the panel (Make a Scene asks
        // for 1920x1080 on a 1024x768 screen). Palm's SDL clamped to the device;
        // SDL2 fails such a window and returns NULL, and callers that do not check
        // dereference it and die. A software surface gets fullscreen instead, so
        // sdl12-compat scales the whole of it down to the panel; a 720x1612
        // surface clamped from 800x600 held the title's layout with its right
        // edge cut off (Anagramarama HD). The clamp stays for when that fails.
        if (!(flags & SDL_OPENGL) && sw_frame_wanted(w, h, sw, sh)) {
            void *sym = dlsym(RTLD_DEFAULT, "pdk_gl2_begin");
            memcpy(&sw_begin, &sym, sizeof(sw_begin));
            if (!sw_begin)
                TRACE("SetVideoMode: no libgles2frame, a %dx%d software surface stays upright", w, h);
        }
        if (gl_begin) {
            const int rw = w, rh = h;
            present_palm_frame(getenv("PDK_DEVICES"), getenv("PDK_ART_SCREEN"), &w, &h);
            if (w != rw || h != rh)
                TRACE("SetVideoMode: %dx%d asked, %dx%d given (devices %s, art %s)", rw, rh, w, h,
                      getenv("PDK_DEVICES") ? getenv("PDK_DEVICES") : "-",
                      getenv("PDK_ART_SCREEN") ? getenv("PDK_ART_SCREEN") : "-");
        }
        asked_w = w;
        asked_h = h;
        if (sw_begin) {
            TRACE("SetVideoMode: %dx%d software surface, turned in a frame of its own, %dx%d window",
                  w, h, sw, sh);
            flags = (flags & ~(uint32_t)SDL_FULLSCREEN) | SDL_OPENGL;
            w = sw;
            h = sh;
        } else if (gl_begin && sw > 0 && sh > 0) {
            // The window is a plain one at the display's size, which the compositor
            // configures to the card (720x1390 on a Brax3). A fullscreen window
            // instead gets a buffer the size of the panel, which the compositor
            // then squeezes into the card, 14% flatter. The title is told its own
            // size below, and draws into a framebuffer of that size.
            TRACE("SetVideoMode: %dx%d GL title, own framebuffer, %dx%d window", w, h, sw, sh);
            flags &= ~(uint32_t)SDL_FULLSCREEN;
            w = sw;
            h = sh;
        } else if (!getenv("PDK_NO_CLAMP") && sw > 0 && sh > 0 && (w > sw || h > sh)) {
            TRACE("SetVideoMode: oversized %dx%d, scaled down to %dx%d (fullscreen)", w, h, sw, sh);
            flags |= SDL_FULLSCREEN;
            clamp_w = sw;
            clamp_h = sh;
        }

        // And the opposite case: a title that hardcodes a Palm-era mode (Monopoly
        // asks for its own size, not 0x0) gets a window of exactly that size, which
        // on a 800x1280 panel is a small rectangle in the corner. Palm never had to
        // deal with this - the mode always matched the device.
        //
        // Ask for fullscreen rather than stretching the mode itself: sdl12-compat
        // then keeps the 1.2 surface at the size the game asked for and scales it to
        // the output, preserving aspect ratio, which is what these fixed-layout
        // titles need. Growing w/h instead would hand the game a bigger surface than
        // its artwork and UI hit-boxes were built for.
        //
        // Only for windowed modes that are genuinely smaller than the panel, so a
        // title that already matches the display is untouched.
        if (!gl_begin && !sw_begin && !getenv("PDK_NO_UPSCALE") && !(flags & SDL_FULLSCREEN)
            && sw > 0 && sh > 0 && w > 0 && h > 0 && (w < sw || h < sh)) {
            TRACE("SetVideoMode: upscaling %dx%d to fill %dx%d (fullscreen)",
                  w, h, sw, sh);
            flags |= SDL_FULLSCREEN;
        }

        // Tell the GLES shim what the game thinks its screen is. A GL title draws
        // into the window through its own context, so sdl12-compat's surface
        // scaling never touches it and libGLES_CM.so has to scale the viewport
        // instead - which it cannot do without knowing this size. Same process,
        // so the environment is the whole channel.
        if (flags & SDL_OPENGL) {
            char buf[16];
            snprintf(buf, sizeof buf, "%d", w);
            setenv("PDK_GL_MODE_WIDTH", buf, 1);
            snprintf(buf, sizeof buf, "%d", h);
            setenv("PDK_GL_MODE_HEIGHT", buf, 1);
        }

        // Also kept in-process for scale_mouse().
        pdkshim_mode_w = w;
        pdkshim_mode_h = h;
        pdkshim_mode_gl = (flags & SDL_OPENGL) != 0;
    }
    if (bpp <= 0)
        bpp = 32;

    // Optional, OFF by default: hand back the existing surface when a mode-set is
    // identical, instead of rebuilding the window. Seemed like a good idea to damp
    // repeated mode-sets, but engines that legitimately re-set every frame expect a
    // real reinit and crash when they get a recycled surface. Opt in per title.
    static SDL_Surface *cached;
    static int c_w, c_h, c_bpp;
    static uint32_t c_flags;

    if (cached && !sw_begin && !s_sw && w == c_w && h == c_h && bpp == c_bpp && flags == c_flags
        && getenv("PDK_MODE_CACHE")) {
        TRACE("SetVideoMode(%d,%d,%d,0x%x) - identical, reusing surface %p",
              w, h, bpp, flags, (void *)cached);
        return cached;
    }

    // A new mode: the last screen goes, as sdl12-compat's own does. sdl12-compat
    // finds the old window's context current on this thread, as it left it.
    sw_take();
    sw_release();
    s_sw_window = s_sw_context = NULL;
    TRACE("SetVideoMode(%d,%d,%d,0x%x)", w, h, sw_begin ? 32 : bpp, flags);
    card_fullscreen_windowed(!(flags & SDL_FULLSCREEN));
    SDL_Surface *s = real(w, h, sw_begin ? 32 : bpp, flags);
    if (sw_begin) {
        SDL_Surface *screen = s && sw_begin(asked_w, asked_h) ? sw_screen(asked_w, asked_h, bpp) : NULL;
        if (!screen) {
            TRACE("  -> no frame for the %dx%d software surface: upright after all", asked_w, asked_h);
            s_sw_refused = 1;
            s = SDL_SetVideoMode(orig_w, orig_h, orig_bpp, orig_flags);
            s_sw_refused = 0;
            return s;
        }
        s_sw = screen;
        s_sw_mode = (struct sw_mode){ orig_w, orig_h, orig_bpp, orig_flags };
        s_sw_missed = 0;
        if (sdl2_gl_found()) {
            s_sw_window = sdl2_gl.cur_window();
            s_sw_context = sdl2_gl.cur_context();
            if (s_sw_window && s_sw_context)
                sw_let_go();      // for whichever thread flips first
            else
                s_sw_window = s_sw_context = NULL;
        }
        s_late_w = s_late_h = s_late_swaps = 0;   // no GL title's frame to wait for
        s_late_surface = NULL;
        set_frame_family(1);
        pdkshim_mode_w = asked_w;
        pdkshim_mode_h = asked_h;
        pdkshim_mode_gl = 1;     // its touches go through the frame
        cached = NULL;
        s_screen = screen;
        s_screen_gl = 0;
        TRACE("  -> drawing into its own %dx%d surface (%d bits), turned onto the card",
              asked_w, asked_h, screen->format ? ((SDL_PixelFormat *)screen->format)->BitsPerPixel : 0);
        // The first frame, still blank, goes out here, on the stack of the
        // thread that set the mode. Presenting it compiles the frame's shaders
        // (llvmpipe JITs them with LLVM, deep in the stack), and a title may
        // flip from a stack of its own: Smart Office flips from its own
        // threads, whose stacks are blocks of its heap, and LLVM ran off the
        // end of one into the heap below it.
        if (!s_sw_no_blank)
            sw_present();
        return screen;
    }
    if (!s && clamp_w > 0) {
        TRACE("SetVideoMode(%d,%d) failed, clamping to %dx%d", w, h, clamp_w, clamp_h);
        w = clamp_w;
        h = clamp_h;
        pdkshim_mode_w = w;
        pdkshim_mode_h = h;
        s = real(w, h, bpp, flags);
    }
    s_late_w = s_late_h = s_late_swaps = 0;
    s_late_surface = NULL;
    if (gl_begin && s) {
        // A title that links libGLES_CM may still draw with GLES 2 (NME's
        // engine links both): the GLES 1 shim then declines, and GLES 2's takes it.
        const int gl1_loaded = gl_begin != gl2_begin;
        int framed = gl_begin(asked_w, asked_h);
        int gl2 = framed && gl_begin == gl2_begin;
        if (!framed && gl2_begin && gl_begin != gl2_begin)
            framed = gl2 = gl2_begin(asked_w, asked_h);
        set_frame_family(gl2);
        if (framed) {
            own_size(s, asked_w, asked_h);
            TRACE("  -> drawing into its own %dx%d framebuffer", asked_w, asked_h);
        } else {
            TRACE("  -> no framebuffer of its own: viewport scaling of %dx%d", asked_w, asked_h);
            if (!gl1_loaded) {
                s_late_w = asked_w;
                s_late_h = asked_h;
                s_late_surface = s;
            }
        }
        // Either way the title's own size is what touches map to and, without a
        // framebuffer of its own, what the GLES shim scales viewports from.
        char buf[16];
        snprintf(buf, sizeof buf, "%d", asked_w);
        setenv("PDK_GL_MODE_WIDTH", buf, 1);
        snprintf(buf, sizeof buf, "%d", asked_h);
        setenv("PDK_GL_MODE_HEIGHT", buf, 1);
        pdkshim_mode_w = asked_w;
        pdkshim_mode_h = asked_h;
    }
    if (s && (flags & SDL_OPENGL))
        gl_screen_pixels(s);
    if (s) { cached = s; c_w = w; c_h = h; c_bpp = bpp; c_flags = flags; }
    s_screen = s;
    s_screen_gl = s && (flags & SDL_OPENGL);

    // Diagnostic only. Checked and ruled out as the cause of the FIFA/NFS SIGFPE:
    // sdl12-compat already reports a correct pitch for GL surfaces (pixels is NULL,
    // which is normal for SDL_OPENGL).
    if (s)
        TRACE("  -> surface %dx%d pitch=%u pixels=%p", s->w, s->h,
              (unsigned)s->pitch, s->pixels);
    else
        TRACE("  -> SetVideoMode FAILED (NULL)");
    return s;
}

// ------------------------------------------------------------- event filtering
//
// webOS PDK apps were always fullscreen at a fixed device resolution, so they were
// never written to handle a resize sensibly. Under a real compositor sdl12-compat
// does emit SDL_VIDEORESIZE, and engines that respond by calling SetVideoMode again
// end up in a feedback loop. Drop those events by default; PDK_ALLOW_RESIZE keeps
// them for anything that genuinely wants to react.

#define SDL12_VIDEORESIZE 16
// SDL 1.2's SDL_EventType, for the input trace below.
#define SDL12_ACTIVEEVENT      1
#define SDL12_KEYDOWN          2
#define SDL12_KEYUP            3
#define SDL12_MOUSEMOTION      4
#define SDL12_MOUSEBUTTONDOWN  5
#define SDL12_MOUSEBUTTONUP    6

typedef int (*pollevent_fn)(void *);
typedef int (*waitevent_fn)(void *);

// Whether to swallow SDL_VIDEORESIZE. This is genuinely per-engine, not a global
// win: most titles were written for a fixed fullscreen device and mishandle a
// resize (Monopoly, Tiger Woods and Bubble Bash all need these dropped), but
// Haxe/NME re-sets the video mode ~11x a second as normal operation and breaks if
// its resize events disappear. Default on, per-app opt-out via pdk.env:
//     PDK_ALLOW_RESIZE=1
static int drop_resize(void)
{
    static int v = -1;
    if (v < 0) v = getenv("PDK_ALLOW_RESIZE") ? 0 : 1;
    return v;
}

// SDL 1.2's SDL_Event has the type in its first byte.
static int is_resize(const void *ev)
{
    return ev && *(const unsigned char *)ev == SDL12_VIDEORESIZE;
}

// What actually reaches the game, when PDK_SHIM_DEBUG is on. Touch arriving at
// the client (wl_touch.down in WAYLAND_DEBUG) says nothing about whether it
// survives SDL2's synthetic-mouse step and sdl12-compat's translation, and those
// are three different bugs in three different places. Capped so a game polling
// every frame cannot flood the journal.
static void trace_event(const void *ev, const char *from)
{
    static int seen;
    if (!ev || seen >= trace_max()) return;
    unsigned char type = *(const unsigned char *)ev;
    if (type == SDL12_MOUSEMOTION || type == SDL12_MOUSEBUTTONDOWN ||
        type == SDL12_MOUSEBUTTONUP) {
        // Both SDL 1.2 mouse event structs put Uint16 x,y at offsets 4 and 6:
        // three Uint8 fields, then the Uint16 pair lands on its alignment.
        const unsigned char *b = ev;
        unsigned x = (unsigned)b[4] | ((unsigned)b[5] << 8);
        unsigned y = (unsigned)b[6] | ((unsigned)b[7] << 8);
        TRACE("%s: type=%u at %u,%u which=%u button=%u", from, type, x, y, b[1], b[2]);
        seen++;
    } else if (type == SDL12_ACTIVEEVENT) {
        const unsigned char *b = ev;
        TRACE("%s: active gain=%u state=0x%x", from, b[1], b[2]);
        seen++;
    } else if (type == SDL12_KEYDOWN || type == SDL12_KEYUP) {
        TRACE("%s: key event type=%u", from, type);
        seen++;
    }
}

// Mouse events carry the same unscaled, clamped position as the polled state, so
// a title that reads events instead of polling gets its clicks in the wrong place
// - which is how a game can feel responsive everywhere and still have its OK and
// Back buttons do nothing. Rewrite the coordinates in place.
//
// The event's own x,y cannot be repaired (they are already clamped), so this uses
// the pointer position SDL2 has right now. For a tap that is the position the
// event refers to; a fast drag can be a frame stale, which is the trade for not
// having to reimplement sdl12-compat's event translation.
// PDK_RELATIVE_MOUSE: the title is given sdl12-compat's relative mouse mode.
static int relative_mouse(void)
{
    const char *rel = getenv("PDK_RELATIVE_MOUSE");
    return rel && *rel && strcmp(rel, "0") != 0;
}

// The position of the last mouse event the title took. A motion's xrel,yrel
// are made the way from there to its x,y: Palm's SDL gave them so, and Art of
// Glow finds the stroke a motion continues at x - xrel, y - yrel, which must
// be where the last one ended. Scaled apart from x,y, and with x,y read later
// than the motion was queued, they pointed elsewhere, and a drag drew only the
// dot of its first touch.
static int s_taken, s_taken_x, s_taken_y;

static void note_taken(const void *ev)
{
    const unsigned char *b = ev;
    if (!b || (b[0] != SDL12_MOUSEMOTION && b[0] != SDL12_MOUSEBUTTONDOWN && b[0] != SDL12_MOUSEBUTTONUP))
        return;
    s_taken_x = (int)((unsigned)b[4] | ((unsigned)b[5] << 8));
    s_taken_y = (int)((unsigned)b[6] | ((unsigned)b[7] << 8));
    s_taken = 1;
}

static void fix_event_coords(void *ev)
{
    if (!ev) return;
    unsigned char *b = ev;
    unsigned char type = b[0];
    if (type != SDL12_MOUSEMOTION && type != SDL12_MOUSEBUTTONDOWN &&
        type != SDL12_MOUSEBUTTONUP)
        return;

    // "which": Palm's SDL put the finger number here, 0 for the first finger,
    // and Gameloft titles (Hero of Sparta, N.O.V.A.) index their touch slots
    // with it. sdl12-compat copies SDL2's mouse id instead, and for a touch that
    // is SDL_TOUCH_MOUSEID (-1), so button events arrive as finger 255 and
    // those games drop every press. Only one pointer gets through sdl12-compat,
    // so it is always the first finger.
    b[1] = 0;

    int x = 0, y = 0;
    if (!scale_mouse(&x, &y)) return;

    if (type == SDL12_MOUSEMOTION) {
        // xrel,yrel follow x,y as Sint16; scale them by the same ratio so drags
        // move by the distance the game expects.
        int sw = 0, sh = 0;
        static int (*frame_size)(int *, int *);
        static int frame_probed = -1;
        if (frame_probed != frame_state()) {
            frame_probed = frame_state();
            void *sym = frame_fn("frame_size");
            memcpy(&frame_size, &sym, sizeof(frame_size));
        }
        if (!frame_size || !frame_size(&sw, &sh))
            SDL_WebOsHookGetDisplayRect(NULL, NULL, &sw, &sh);
        short xrel = (short)((unsigned)b[8] | ((unsigned)b[9] << 8));
        short yrel = (short)((unsigned)b[10] | ((unsigned)b[11] << 8));
        // a turned frame: a drag along the card is one across the picture.
        // Top to the right, the picture's x runs down the card and its y to
        // the left; top to the left, its x runs up and its y to the right.
        const int turn = frame_turn();
        if (turn == 1 || turn == 3) {
            // negated in int, so that -32768 comes out 32767, not itself
            const int across = xrel, along = yrel;
            const int nx = turn == 1 ? along : -along, ny = turn == 1 ? -across : across;
            xrel = (short)(nx > 32767 ? 32767 : nx);
            yrel = (short)(ny > 32767 ? 32767 : ny);
            const int t = sw;    // and the picture is sh wide and sw high
            sw = sh;
            sh = t;
        }
        if (sw > 0 && sh > 0) {
            xrel = (short)((long)xrel * pdkshim_mode_w / sw);
            yrel = (short)((long)yrel * pdkshim_mode_h / sh);
        }
        // in relative mouse mode the position does not follow the motion
        if (s_taken && !relative_mouse()) {
            xrel = (short)(x - s_taken_x);
            yrel = (short)(y - s_taken_y);
        }
        b[8] = (unsigned char)(xrel & 0xff);
        b[9] = (unsigned char)((xrel >> 8) & 0xff);
        b[10] = (unsigned char)(yrel & 0xff);
        b[11] = (unsigned char)((yrel >> 8) & 0xff);
    }

    b[4] = (unsigned char)(x & 0xff);
    b[5] = (unsigned char)((x >> 8) & 0xff);
    b[6] = (unsigned char)(y & 0xff);
    b[7] = (unsigned char)((y >> 8) & 0xff);
}

int SDL_PollEvent(void *event)
{
    static pollevent_fn real;
    if (!real) real = (pollevent_fn)dlsym(RTLD_NEXT, "SDL_PollEvent");
    if (!real) return 0;

    card_fullscreen_poll();
    for (;;) {
        int r = real(event);
        if (r > 0) { fix_event_coords(event); note_taken(event); trace_event(event, "PollEvent"); }
        if (r <= 0 || !drop_resize() || !is_resize(event))
            return r;
        TRACE("dropping SDL_VIDEORESIZE");
        if (!event) return r;      // caller only asked whether an event exists
    }
}

int SDL_WaitEvent(void *event)
{
    static waitevent_fn real;
    if (!real) real = (waitevent_fn)dlsym(RTLD_NEXT, "SDL_WaitEvent");
    if (!real) return 0;

    card_fullscreen_poll();     // and sdl12-compat waits in SDL_PollEvent, above
    for (;;) {
        int r = real(event);
        if (r > 0) { fix_event_coords(event); note_taken(event); trace_event(event, "WaitEvent"); }
        if (r <= 0 || !drop_resize() || !is_resize(event))
            return r;
        TRACE("dropping SDL_VIDEORESIZE (wait)");
    }
}

// The title quits video, or all of SDL: SDL2 closes its Wayland connection
// then, so what the card's full screen made on it goes first. A title may quit
// and set a mode again; that starts afresh.
#define SDL12_INIT_VIDEO 0x20u

void SDL_QuitSubSystem(uint32_t flags)
{
    typedef void (*quitsub_fn)(uint32_t);
    static quitsub_fn real;
    if (!real) {
        void *sym = dlsym(RTLD_NEXT, "SDL_QuitSubSystem");
        memcpy(&real, &sym, sizeof(real));
    }
    if (flags & SDL12_INIT_VIDEO)
        card_fullscreen_video_quit();
    if (real)
        real(flags);
}

void SDL_Quit(void)
{
    typedef void (*quit_fn)(void);
    static quit_fn real;
    if (!real) {
        void *sym = dlsym(RTLD_NEXT, "SDL_Quit");
        memcpy(&real, &sym, sizeof(real));
    }
    card_fullscreen_video_quit();
    if (real)
        real();
}

// SDL 1.2's SDL_Event: its largest members are the keyboard event (20 bytes)
// and, with 64-bit pointers, the user event (24).
struct sdl12_user_event { uint8_t type; int code; void *data1, *data2; };
#define SDL12_EVENT_SIZE (sizeof(struct sdl12_user_event) > 20 ? sizeof(struct sdl12_user_event) : 20u)
#define SDL12_PEEKEVENT 1
#define SDL12_GETEVENT  2

// Events taken in a batch, as SDL_PollEvent's are one at a time: PCSX
// ReARMed (libpicofe) reads its input with SDL_PeepEvents, and its menu's
// touch buttons took no tap.
int SDL_PeepEvents(void *events, int numevents, int action, uint32_t mask)
{
    typedef int (*peep_fn)(void *, int, int, uint32_t);
    static peep_fn real;
    if (!real) {
        void *sym = dlsym(RTLD_NEXT, "SDL_PeepEvents");
        memcpy(&real, &sym, sizeof(real));
    }
    if (!real)
        return -1;
    card_fullscreen_poll();
    const int r = real(events, numevents, action, mask);
    if (events && (action == SDL12_PEEKEVENT || action == SDL12_GETEVENT))
        for (int i = 0; i < r && i < numevents; i++) {
            unsigned char *ev = (unsigned char *)events + (size_t)i * SDL12_EVENT_SIZE;
            fix_event_coords(ev);
            if (action == SDL12_GETEVENT)       // a peek leaves it queued
                note_taken(ev);
            trace_event(ev, "PeepEvents");
        }
    return r;
}

// An event filter sees each event as it is queued, before SDL_PollEvent can fix
// it, and a title may take its touches there and drop them from the queue:
// Radiant Defense and Robotek HD do, and their menus took no tap. The title's
// filter is given each mouse event fixed as SDL_PollEvent fixes it, on a copy,
// as the event in the queue is not the filter's to change. An event the filter
// keeps is fixed again when polled, to the same result.
typedef int (*eventfilter_fn)(const void *);
static eventfilter_fn s_title_filter;

static int shim_event_filter(const void *event)
{
    eventfilter_fn f = __atomic_load_n(&s_title_filter, __ATOMIC_ACQUIRE);
    if (!f) return 1;
    const unsigned char *b = event;
    if (b && (b[0] == SDL12_MOUSEMOTION || b[0] == SDL12_MOUSEBUTTONDOWN ||
              b[0] == SDL12_MOUSEBUTTONUP)) {
        // the SDL 1.2 event union, at least as large as any of its members (20
        // bytes on 32-bit ARM); a mouse event takes its first 12
        _Alignas(8) unsigned char copy[32];
        memcpy(copy, b, 12);
        memset(copy + 12, 0, sizeof copy - 12);
        fix_event_coords(copy);
        trace_event(copy, "EventFilter");
        const int keep = f(copy);
        if (!keep)                              // taken here: it is not polled
            note_taken(copy);
        return keep;
    }
    return f(event);
}

void SDL_SetEventFilter(eventfilter_fn filter)
{
    static void (*real)(eventfilter_fn);
    if (!real) {
        void *sym = dlsym(RTLD_NEXT, "SDL_SetEventFilter");
        memcpy(&real, &sym, sizeof(real));
    }
    if (!real) return;
    __atomic_store_n(&s_title_filter, filter, __ATOMIC_RELEASE);
    real(filter ? shim_event_filter : NULL);
}

eventfilter_fn SDL_GetEventFilter(void)
{
    return __atomic_load_n(&s_title_filter, __ATOMIC_ACQUIRE);
}

// ------------------------------------------------------------ SDL_GetVideoInfo
//
// A title made for one device is given that device's screen (SetVideoMode
// above, PDL_GetScreenMetrics in libpdl), and has to be told the same screen
// when it asks SDL. Bubbbles lays out a 320-wide screen of the shape
// current_w/h gives and hit-tests touches in it: told the panel while drawing
// into a Pre's 320x480, it drew only a corner of its layout.

typedef struct sdl12_videoinfo {
    uint32_t flags;     // the hw_available ... blit_fill bitfields
    uint32_t video_mem;
    void *vfmt;
    int current_w;
    int current_h;
} sdl12_videoinfo;

const sdl12_videoinfo *SDL_GetVideoInfo(void)
{
    static const sdl12_videoinfo *(*real)(void);
    if (!real) {
        void *sym = dlsym(RTLD_NEXT, "SDL_GetVideoInfo");
        memcpy(&real, &sym, sizeof(real));
    }
    const sdl12_videoinfo *vi = real ? real() : NULL;
    int w = 0, h = 0;
    if (!vi || getenv("PDK_GL_NO_OFFSCREEN") ||
        !present_device_screen(getenv("PDK_DEVICES"), getenv("PDK_ART_SCREEN"), &w, &h))
        return vi;
    static _Thread_local sdl12_videoinfo told;
    told = *vi;
    told.current_w = w;
    told.current_h = h;
    return &told;
}

// -------------------------------------------------------------- SDL_WebOsHook*
//
// libpdl calls these to push window properties into the compositor. On LuneOS the
// PIpc host owns that, so record the state and report success; the values are
// observable through the getters below for anything that wants them.

int SDL_WebOsHookSetOrientation(int orientation)
{
    TRACE("SetOrientation(%d)", orientation);
    __atomic_store_n(&s_orientation, orientation, __ATOMIC_RELAXED);
    return 0;
}

// How the title said it is held, for the GLES shims: a portrait frame on a
// square card is turned by it (present_fit_hint). A title may say it from any
// thread, and the frame is drawn on the one that swaps.
int pdk_sdl_orientation(void);
__attribute__((visibility("default"))) int pdk_sdl_orientation(void)
{
    return __atomic_load_n(&s_orientation, __ATOMIC_RELAXED);
}

// How the GL frame is turned on the card now: 0, 1 (top to the right) or 3 (top
// to the left), from the shim drawing it; 0 without a frame.
static int frame_turn(void)
{
    static int (*turn)(void);
    static int probed = -1;
    if (probed != frame_state()) {
        probed = frame_state();
        void *sym = frame_fn("frame_turn");
        memcpy(&turn, &sym, sizeof(turn));
    }
    return turn ? turn() : 0;
}

int SDL_WebOsHookSetGesturesEnable(int enable)
{
    TRACE("SetGesturesEnable(%d)", enable);
    s_gestures = enable;
    return 0;
}

int SDL_WebOsHookScreenTimeoutEnable(int enable)
{
    TRACE("ScreenTimeoutEnable(%d)", enable);
    s_screen_timeout = enable;
    return 0;
}

int SDL_WebOsHookBannerMessagesEnable(int enable)
{
    TRACE("BannerMessagesEnable(%d)", enable);
    s_banner_msgs = enable;
    return 0;
}

int SDL_WebOsHookCustomPauseUiEnable(int enable)
{
    TRACE("CustomPauseUiEnable(%d)", enable);
    s_pause_ui = enable;
    return 0;
}

int SDL_WebOsHookEnableCompass(int enable)
{
    TRACE("EnableCompass(%d)", enable);
    s_compass = enable;
    return 0;
}

int SDL_WebOsHookIsComponent(void)
{
    return 0;   // never launched as an embedded plugin here
}

// The size the game is actually drawing into, asked of SDL2 rather than assumed.
//
// pdk-run reads the panel from DRM, which is the *physical* mode and never
// changes. LSM rotates by putting a QML Rotation transform around the whole
// shell and swapping the shell's logical size, so on rotation a card is
// reconfigured from 800x1280 to landscape - and every client, including us, is
// simply given a different surface size. Nothing tells us the panel is now
// "sideways", and there is no wl_output transform to read: as far as the client
// is concerned the screen just changed shape.
//
// So trust the window, not the panel. Everything the shim derives from the
// screen size - whether a mode is undersized and should go fullscreen, and how
// touch coordinates map back into the game's space - then follows rotation for
// free, because the window follows it.
static int sdl2_window_size(int *w, int *h)
{
    static void *(*get_current_gl_window)(void);
    static void *(*get_mouse_focus)(void);
    static void (*get_window_size)(void *, int *, int *);
    static int probed;

    if (!probed) {
        probed = 1;
        void *sdl2 = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
        if (sdl2) {
            get_current_gl_window = (void *(*)(void))dlsym(sdl2, "SDL_GL_GetCurrentWindow");
            get_mouse_focus = (void *(*)(void))dlsym(sdl2, "SDL_GetMouseFocus");
            get_window_size = (void (*)(void *, int *, int *))dlsym(sdl2, "SDL_GetWindowSize");
        }
        if (!get_window_size)
            TRACE("no SDL2 SDL_GetWindowSize; falling back to the panel size");
    }
    if (!get_window_size)
        return 0;

    // GL titles have a current context; the rest are found through mouse focus.
    void *win = get_current_gl_window ? get_current_gl_window() : NULL;
    if (!win && get_mouse_focus)
        win = get_mouse_focus();
    if (!win)
        return 0;

    int ww = 0, wh = 0;
    get_window_size(win, &ww, &wh);
    if (ww <= 0 || wh <= 0)
        return 0;

    if (w) *w = ww;
    if (h) *h = wh;
    return 1;
}

// The panel size, before any window exists. SDL_GetWindowSize needs a window;
// this does not, which is exactly the SetVideoMode case - the game asks how big
// the screen is in order to decide what mode to request.
static int sdl2_display_size(int *w, int *h)
{
    // Matches SDL 2's SDL_DisplayMode. Only w/h are read.
    struct sdl2_mode { unsigned format; int w; int h; int refresh; void *driverdata; };
    static int (*get_desktop_mode)(int, struct sdl2_mode *);
    static int probed;

    if (!probed) {
        probed = 1;
        void *sdl2 = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
        if (sdl2)
            get_desktop_mode = (int (*)(int, struct sdl2_mode *))
                               dlsym(sdl2, "SDL_GetDesktopDisplayMode");
        if (!get_desktop_mode)
            TRACE("no SDL2 SDL_GetDesktopDisplayMode; falling back to 1024x768");
    }
    if (!get_desktop_mode)
        return 0;

    struct sdl2_mode m = {0, 0, 0, 0, NULL};
    if (get_desktop_mode(0, &m) != 0 || m.w <= 0 || m.h <= 0)
        return 0;

    if (w) *w = m.w;
    if (h) *h = m.h;
    return 1;
}

int SDL_WebOsHookGetDisplayRect(int *x, int *y, int *w, int *h)
{
    if (x) *x = 0;
    if (y) *y = 0;

    // The live window wins once there is one. PDK_SCREEN_* stays the fallback:
    // SDL_SetVideoMode asks for this before any window exists, and that is
    // exactly when the panel size is the right answer.
    int ww = 0, wh = 0;
    if (!getenv("PDK_NO_WINDOW_SIZE") && sdl2_window_size(&ww, &wh)) {
        if (w) *w = ww;
        if (h) *h = wh;
        return 0;
    }

    // An explicit override wins next - some titles need a specific size and
    // ship one in their pdk.env.
    const char *ws = getenv("PDK_SCREEN_WIDTH");
    const char *hs = getenv("PDK_SCREEN_HEIGHT");
    if (ws && hs) {
        if (w) *w = atoi(ws);
        if (h) *h = atoi(hs);
        return 0;
    }

    // Otherwise ask SDL2 for the real panel. Defaulting to 1024x768 here was
    // wrong on any device that is not a TouchPad: on a 1080x2220 phone a
    // 320x480 title was upscaled to fill "1024x768" and then landed in a
    // fullscreen surface more than twice that tall, so it did not fit the
    // screen at all.
    int dw = 0, dh = 0;
    if (sdl2_display_size(&dw, &dh)) {
        if (w) *w = dw;
        if (h) *h = dh;
        return 0;
    }

    if (w) *w = ws ? atoi(ws) : 1024;
    if (h) *h = hs ? atoi(hs) : 768;
    return 0;
}

const char *SDL_WebOsHookGetAlsaDeviceName(void)
{
    const char *dev = getenv("PDK_ALSA_DEVICE");
    return dev ? dev : "default";
}

int SDL_WebOsHookLSCall(const char *uri, const char *payload)
{
    // libpdl owns the real luna-service2 path now; keep this as a no-op so any
    // direct caller degrades instead of crashing.
    TRACE("LSCall(%s, %s) - ignored, use libpdl", uri ? uri : "", payload ? payload : "");
    return 0;
}

int SDL_WebOsHookRegisterResizeCallback(void (*cb)(int, int))
{
    s_resize_cb = cb;
    return 0;
}

int SDL_WebOsHookRegisterActivateCallback(void (*cb)(int))
{
    s_activate_cb = cb;
    return 0;
}

int SDL_WebOsHookRegisterPausedCallback(void (*cb)(int))
{
    s_paused_cb = cb;
    return 0;
}

// ------------------------------------------------- Palm multi-touch extension
//
// Palm added a "multi mouse" API so games could read several touch points.
// sdl12-compat has no equivalent, so report point 0 from the normal mouse state
// and nothing for the rest. Good enough for single-touch play; Azada HD and
// Bubble Bash link these and will not start without them.

typedef unsigned char Uint8;
typedef Uint8 (*mousestate_fn)(int *, int *);

// Mouse position, mapped back into the coordinate space the game believes in.
//
// A title that hardcodes 320x480 gets a fullscreen 800x1280 window, and
// sdl12-compat hands its 1.2 surface the pointer position in *window* pixels,
// clamped to the surface bounds. So a tap anywhere past x=320 or y=480 - which is
// most of the panel - arrives as exactly (320,480), and the game reads every touch
// as the bottom-right corner. This is the input half of the same problem the GLES
// shim fixes for pixels: sdl12-compat is not scaling this title, so nothing maps.
//
// Ask SDL2 directly for the unclamped window position and scale it ourselves. The
// clamped value cannot be repaired after the fact - the information is gone by the
// time it reaches us - which is why this reaches past sdl12-compat rather than
// adjusting what it returns.
static int sdl2_mouse_state(int *wx, int *wy)
{
    static unsigned (*fn)(int *, int *);
    static int probed;
    if (!probed) {
        probed = 1;
        void *sdl2 = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
        if (sdl2) fn = (unsigned (*)(int *, int *))dlsym(sdl2, "SDL_GetMouseState");
        if (!fn) TRACE("no SDL2 SDL_GetMouseState; mouse stays unscaled");
    }
    if (!fn) return -1;
    return (int)fn(wx, wy);
}


static int scale_mouse(int *x, int *y)
{
    int sw = 0, sh = 0;
    if (getenv("PDK_NO_INPUT_SCALE")) return 0;
    if (pdkshim_mode_w <= 0 || pdkshim_mode_h <= 0) return 0;
    // A software surface: sdl12-compat scales it to the window, keeping its
    // aspect, and hands the pointer over in the surface's own pixels already.
    // Stretching that over the window again put an 800x600 title's taps rows
    // away from the finger (Anagramarama HD).
    if (!pdkshim_mode_gl) return 0;

    // A GL title drawing into its own framebuffer: map through the rectangle the
    // GLES shim draws that frame into, so a touch lands where the picture is.
    static int (*gl_map)(int, int, int *, int *);
    static int gl_map_probed = -1;
    if (gl_map_probed != frame_state()) {
        gl_map_probed = frame_state();
        void *sym = frame_fn("map_point");
        memcpy(&gl_map, &sym, sizeof(gl_map));
    }
    if (gl_map) {
        int wx = 0, wy = 0, fx = 0, fy = 0;
        if (sdl2_mouse_state(&wx, &wy) >= 0 && gl_map(wx, wy, &fx, &fy)) {
            if (x) *x = fx;
            if (y) *y = fy;
            return 1;
        }
    }
    SDL_WebOsHookGetDisplayRect(NULL, NULL, &sw, &sh);
    if (sw <= 0 || sh <= 0) return 0;
    if (sw == pdkshim_mode_w && sh == pdkshim_mode_h) return 0;  // nothing to map

    int wx = 0, wy = 0;
    if (sdl2_mouse_state(&wx, &wy) < 0) return 0;

    int mw = pdkshim_mode_w, mh = pdkshim_mode_h;
    int lx = (int)((long)wx * mw / sw);
    int ly = (int)((long)wy * mh / sh);


    if (x) *x = lx < 0 ? 0 : (lx > mw - 1 ? mw - 1 : lx);
    if (y) *y = ly < 0 ? 0 : (ly > mh - 1 ? mh - 1 : ly);
    return 1;
}

Uint8 SDL_GetMouseState(int *x, int *y)
{
    static mousestate_fn real;
    if (!real) real = (mousestate_fn)dlsym(RTLD_NEXT, "SDL_GetMouseState");
    if (!real) { if (x) *x = 0; if (y) *y = 0; return 0; }
    Uint8 r = real(x, y);
    int scaled = scale_mouse(x, y);
    if (verbose()) {
        static int seen;
        static int lx = -1, ly = -1;
        int cx = x ? *x : -1, cy = y ? *y : -1;
        if (seen < trace_max() && (r || cx != lx || cy != ly)) {
            TRACE("GetMouseState -> %d,%d buttons=0x%x%s", cx, cy, (unsigned)r,
                  scaled ? " (scaled)" : "");
            lx = cx; ly = cy; seen++;
        }
    }
    return r;
}

Uint8 SDL_GetMultiMouseState(int index, int *x, int *y)
{
    static mousestate_fn real;
    if (!real) real = (mousestate_fn)dlsym(RTLD_NEXT, "SDL_GetMouseState");
    if (index != 0 || !real) { if (x) *x = 0; if (y) *y = 0; return 0; }
    Uint8 r = real(x, y);
    // the same window-to-game mapping as SDL_GetMouseState: Atlantis Sky Patrol
    // reads its touches only here, and without it every tap below the top of
    // the screen landed short of where it was made
    (void)scale_mouse(x, y);
    if (verbose()) {
        static int seen;
        static Uint8 last;
        if (seen < trace_max() && r != last) {  // presses and releases, not every poll
            last = r;
            TRACE("GetMultiMouseState(%d) -> %d,%d buttons=0x%x",
                  index, x ? *x : -1, y ? *y : -1, (unsigned)r);
            seen++;
        }
    }
    return r;
}

// A hidden cursor never reaches sdl12-compat. It takes a hidden cursor in a
// grabbed window (every fullscreen one) for SDL2's relative mouse mode, as SDL
// 1.2 did on a desktop, and then gives clicks at a position it tracks from
// relative motion alone. A touch has none, so every tap in ScummVM's launcher
// landed at 0,0. webOS had no mouse and its SDL reported touches where they
// were, hidden cursor or not. The title is told what it asked for; on a
// touchscreen there is no pointer to draw a cursor for either way.
// PDK_RELATIVE_MOUSE=1 passes the hide through.
int SDL_ShowCursor(int toggle)
{
    static int (*real)(int);
    static int hidden;                          // as the title asked for it
    if (!real) real = (int (*)(int))dlsym(RTLD_NEXT, "SDL_ShowCursor");
    if (relative_mouse())
        return real ? real(toggle) : 0;
    const int was = hidden ? 0 : 1;
    if (toggle >= 0) {
        hidden = toggle == 0;
        if (real) (void)real(1);
        if (hidden) TRACE("SDL_ShowCursor(0): kept shown in sdl12-compat (touches stay absolute)");
    }
    return was;
}

Uint8 SDL_GetRelativeMultiMouseState(int index, int *x, int *y)
{
    static mousestate_fn real;
    if (!real) real = (mousestate_fn)dlsym(RTLD_NEXT, "SDL_GetRelativeMouseState");
    if (index != 0 || !real) { if (x) *x = 0; if (y) *y = 0; return 0; }
    return real(x, y);
}

// ------------------------------------------------------- Palm haptics stubs
//
// SDL 1.2 has no haptics; Palm backported the SDL2 API for the vibrator. Report
// "no haptic device" - callers already handle that (NFS logs a PVibraControl
// error and carries on). Games still need the symbols to resolve at load time.
// PDL_Vibrate remains the working path for rumble.

void *SDL_HapticOpen(int device_index)          { (void)device_index; return NULL; }
void  SDL_HapticClose(void *h)                  { (void)h; }
int   SDL_HapticNewEffect(void *h, void *e)     { (void)h; (void)e; return -1; }
int   SDL_HapticRunEffect(void *h, int e, unsigned int it) { (void)h; (void)e; (void)it; return -1; }
int   SDL_HapticStopEffect(void *h, int e)      { (void)h; (void)e; return -1; }
int   SDL_HapticUpdateEffect(void *h, int e, void *d) { (void)h; (void)e; (void)d; return -1; }
int   SDL_HapticIndex(void *h)                  { (void)h; return -1; }
int   SDL_HapticQuery(void *h)                  { (void)h; return 0; }
int   SDL_NumHaptics(void)                      { return 0; }

// Entry points the PIpc host side can drive once wired up.
void PDKSHIM_NotifyResize(int w, int h)   { if (s_resize_cb)   s_resize_cb(w, h); }
void PDKSHIM_NotifyActivate(int active)   { if (s_activate_cb) s_activate_cb(active); }
void PDKSHIM_NotifyPaused(int paused)     { if (s_paused_cb)   s_paused_cb(paused); }

// ------------------------------------------------ virtual accelerometer joystick
//
// webOS exposed the accelerometer as SDL joystick 0, and it was always present.
// 296 titles in the shipped catalogue call SDL_JoystickOpen and 213 read its axes;
// most do not check the result, so on a machine with no joystick they take NULL
// back and segfault ("accel is null!" is EA's version of the message).
//
// Present one always-available 3-axis device. Its axes are the device's own
// accelerometer, through sensorfw (accel.c); without one they read level (all
// 0), the neutral position for tilt steering. Real joysticks, if any are ever
// present, take precedence. PDK_NO_VJOY disables this.

#define VJOY_AXES 3
static int   s_vjoy_opened;
static char  s_vjoy_handle[64];          // opaque; games only pass it back to us

typedef int (*numjoy_fn)(void);

static int real_numjoysticks(void)
{
    static numjoy_fn real;
    static int probed;
    if (!probed) { real = (numjoy_fn)dlsym(RTLD_NEXT, "SDL_NumJoysticks"); probed = 1; }
    return real ? real() : 0;
}

static int vjoy_active(void)
{
    static int v = -1;
    if (v < 0) v = (getenv("PDK_NO_VJOY") || real_numjoysticks() > 0) ? 0 : 1;
    return v;
}

int SDL_NumJoysticks(void)
{
    if (vjoy_active()) return 1;
    return real_numjoysticks();
}

const char *SDL_JoystickName(int i)
{
    if (vjoy_active()) return i == 0 ? "webOS accelerometer" : NULL;
    const char *(*real)(int) = (const char *(*)(int))dlsym(RTLD_NEXT, "SDL_JoystickName");
    return real ? real(i) : NULL;
}

void *SDL_JoystickOpen(int i)
{
    if (vjoy_active()) {
        if (i != 0) return NULL;
        s_vjoy_opened = 1;
        const int sensor = accel_open() == 0;
        TRACE("SDL_JoystickOpen(0) -> virtual accelerometer (%s)", sensor ? "the device's" : "level");
        return s_vjoy_handle;
    }
    void *(*real)(int) = (void *(*)(int))dlsym(RTLD_NEXT, "SDL_JoystickOpen");
    return real ? real(i) : NULL;
}

static int is_vjoy(void *j) { return vjoy_active() && j == (void *)s_vjoy_handle; }

#define VJOY_PASSTHRU(ret, name, params, args, dflt)                     \
    ret name params {                                                    \
        if (!is_vjoy((void *)j)) {                                       \
            ret (*real) params = (ret (*) params)dlsym(RTLD_NEXT, #name);\
            if (real) return real args;                                  \
        }                                                                \
        return dflt;                                                     \
    }

VJOY_PASSTHRU(int, SDL_JoystickNumAxes,    (void *j), (j), VJOY_AXES)
VJOY_PASSTHRU(int, SDL_JoystickNumButtons, (void *j), (j), 0)
VJOY_PASSTHRU(int, SDL_JoystickNumHats,    (void *j), (j), 0)
VJOY_PASSTHRU(int, SDL_JoystickNumBalls,   (void *j), (j), 0)
VJOY_PASSTHRU(int, SDL_JoystickIndex,      (void *j), (j), 0)

// The newest reading of the device's accelerometer; level (0) until one came.
short SDL_JoystickGetAxis(void *j, int axis)
{
    if (!is_vjoy(j)) {
        short (*real)(void *, int) = (short (*)(void *, int))dlsym(RTLD_NEXT, "SDL_JoystickGetAxis");
        if (real) return real(j, axis);
    }
    static int flips = -1;
    if (flips < 0)
        flips = (int)accel_flips(getenv("PDK_ACCEL_FLIP"));
    struct accel_xyz r;
    if (!accel_read(&r))
        return 0;
    if (!getenv("PDK_ACCEL_NO_TURN"))
        accel_turn(&r, frame_turn());
    return accel_axis(&r, axis, (unsigned)flips);
}

unsigned char SDL_JoystickGetButton(void *j, int b)
{
    if (!is_vjoy(j)) {
        unsigned char (*real)(void *, int) =
            (unsigned char (*)(void *, int))dlsym(RTLD_NEXT, "SDL_JoystickGetButton");
        if (real) return real(j, b);
    }
    (void)b;
    return 0;
}

unsigned char SDL_JoystickGetHat(void *j, int h)
{
    if (!is_vjoy(j)) {
        unsigned char (*real)(void *, int) =
            (unsigned char (*)(void *, int))dlsym(RTLD_NEXT, "SDL_JoystickGetHat");
        if (real) return real(j, h);
    }
    (void)h;
    return 0;
}

int SDL_JoystickOpened(int i)
{
    if (vjoy_active()) return (i == 0) ? s_vjoy_opened : 0;
    int (*real)(int) = (int (*)(int))dlsym(RTLD_NEXT, "SDL_JoystickOpened");
    return real ? real(i) : 0;
}

void SDL_JoystickClose(void *j)
{
    if (is_vjoy(j)) { s_vjoy_opened = 0; accel_close(); return; }
    void (*real)(void *) = (void (*)(void *))dlsym(RTLD_NEXT, "SDL_JoystickClose");
    if (real) real(j);
}

void SDL_JoystickUpdate(void)
{
    void (*real)(void) = (void (*)(void))dlsym(RTLD_NEXT, "SDL_JoystickUpdate");
    if (real) real();
}

// ------------------------------------------------------------ SDL_GL_SwapBuffers
//
// A GL title drawing into its own framebuffer (see SDL_SetVideoMode) has its
// frame put on the card by the GLES shim just before the swap.
// A GL title whose GLES 1 shim was not loaded at its mode-set: Xash3D makes its
// window first and loads its renderer, and libGLES_CM with it, after. It drew
// the 720x1612 it asked for into the 720x1390 card unscaled, its top cut off,
// while touches were scaled to the whole of it: every tap landed rows below.
// Its frame is begun at one of its first swaps instead, once the shim is there.
#define LATE_BEGIN_SWAPS 120
static void late_begin(void)
{
    if (s_late_w <= 0 || s_late_swaps >= LATE_BEGIN_SWAPS)
        return;
    s_late_swaps++;
    void *sym = gles1_sym("pdk_gl_begin");
    if (!sym)
        return;
    int (*begin)(int, int);
    memcpy(&begin, &sym, sizeof(begin));
    const int w = s_late_w, h = s_late_h;
    s_late_w = s_late_h = 0;
    if (!begin(w, h)) {
        TRACE("SDL_GL_SwapBuffers: the GLES 1 shim declines a %dx%d frame", w, h);
        return;
    }
    set_frame_family(0);
    if (s_late_surface)
        own_size(s_late_surface, w, h);
    TRACE("SDL_GL_SwapBuffers: drawing into its own %dx%d framebuffer from now on", w, h);
}

void SDL_GL_SwapBuffers(void)
{
    late_begin();
    static void (*real)(void);
    static void (*present)(void);
    static int probed = -1;
    if (probed != frame_state()) {
        probed = frame_state();
        void *sym = dlsym(RTLD_NEXT, "SDL_GL_SwapBuffers");
        memcpy(&real, &sym, sizeof(real));
        sym = frame_fn("present");
        memcpy(&present, &sym, sizeof(present));
    }
    if (present)
        present();
    if (real)
        real();
    card_fullscreen_presented();
}
