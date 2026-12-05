// Host tests for the GL setup src/sdl_webos_shim.c does in SDL_SetVideoMode:
// which OpenGL ES profile it asks SDL2 for, and which renderer, for GL titles
// and for titles that draw into a software surface. The shim is linked as a
// library in front of tests/sdl2_stub.c, as it sits in front of sdl12-compat
// and SDL2 on a device. Each case runs in its own process, since the shim keeps
// its state in statics and the environment.
//
//   make test

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// the shim's
struct SDL_Surface;
struct SDL_Surface *SDL_SetVideoMode(int w, int h, int bpp, uint32_t flags);
// the stub's
extern int stub_attr[32];
extern int stub_attr_calls;
extern char stub_render_driver[32];
extern uint32_t stub_mode_flags;
extern int stub_mode_calls;
extern int stub_mode_w, stub_mode_h, stub_mode_fail;
typedef struct sdl12_videoinfo { uint32_t flags, video_mem; void *vfmt; int current_w, current_h; } videoinfo;
extern videoinfo stub_vi;
const videoinfo *SDL_GetVideoInfo(void);
void stub_reset(void);
extern unsigned char stub_event[64];
extern int stub_event_pending;
int SDL_PollEvent(void *event);
extern int stub_mouse_x, stub_mouse_y;
extern unsigned stub_mouse_buttons;
extern int pdkshim_mode_w, pdkshim_mode_h, pdkshim_mode_gl;
unsigned char SDL_GetMultiMouseState(int index, int *x, int *y);
unsigned char SDL_GetMouseState(int *x, int *y);
int SDL_ShowCursor(int toggle);
void *SDL_GL_GetProcAddress(const char *proc);
void *SDL_GLES_GetProcAddress(const char *proc);
extern char stub_real_proc;
extern int stub_cursor_shown, stub_cursor_calls;

// Stands in for the GLES shim's mapping from window pixels into the frame a GL
// title draws (found by the SDL shim with dlsym, hence -rdynamic): the frame
// fills the window's width and is squeezed to 1390/1612 of its height.
int pdk_gl_map_point(int wx, int wy, int *fx, int *fy)
{
    *fx = wx;
    *fy = (int)((long)wy * 1612 / 1390);
    return 1;
}
int SDL_WaitEvent(void *event);

// Stands in for libgles2frame, the frame of a GLES 2 title (found with dlsym
// too): it takes the title when gl2_take says so, and maps a touch to twice
// the window point, unlike GLES 1's above.
static int gl2_take = 1, gl2_w, gl2_h, gl2_presents;
int pdk_gl2_begin(int w, int h);
int pdk_gl2_begin(int w, int h)
{
    gl2_w = w;
    gl2_h = h;
    return gl2_take;
}
void pdk_gl2_present(void);
void pdk_gl2_present(void) { gl2_presents++; }
int pdk_gl2_map_point(int wx, int wy, int *fx, int *fy);
int pdk_gl2_map_point(int wx, int wy, int *fx, int *fy)
{
    *fx = wx * 2;
    *fy = wy * 2;
    return 1;
}
void SDL_GL_SwapBuffers(void);
typedef struct { uint32_t flags; void *format; int w, h; } surface_head;  // the shim's SDL_Surface

#define SDL_OPENGL 0x00000002u
#define SDL_FULLSCREEN 0x80000000u
#define PROFILE_MASK 21
#define MAJOR 17
#define MINOR 18
#define PROFILE_ES 0x0004

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void set_video_mode(uint32_t flags)
{
    stub_reset();
    // the panel size, so the shim does not ask SDL2 for it
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    CHECK(SDL_SetVideoMode(720, 1612, 32, flags) != NULL);
    CHECK(stub_mode_calls == 1);
}

static void software_surface_gets_gles2_and_its_renderer(void)
{
    unsetenv("SDL_RENDER_DRIVER");
    set_video_mode(0);
    CHECK(stub_attr[PROFILE_MASK] == PROFILE_ES);
    CHECK(stub_attr[MAJOR] == 2);
    CHECK(stub_attr[MINOR] == 0);
    CHECK(strcmp(stub_render_driver, "opengles2") == 0);
    CHECK(!(stub_mode_flags & SDL_OPENGL));
}

static void renderer_from_pdk_env_is_kept(void)
{
    setenv("SDL_RENDER_DRIVER", "software", 1);
    set_video_mode(0);
    CHECK(strcmp(stub_render_driver, "software") == 0);
    CHECK(stub_attr[PROFILE_MASK] == PROFILE_ES);
}

static void no_gles_leaves_sdl2_alone(void)
{
    unsetenv("SDL_RENDER_DRIVER");
    setenv("PDK_NO_GLES", "1", 1);
    set_video_mode(0);
    CHECK(stub_attr_calls == 0);
    CHECK(stub_render_driver[0] == 0);
}

static void gl_title_gets_its_profile_but_no_renderer(void)
{
    unsetenv("SDL_RENDER_DRIVER");
    setenv("PDK_GLES_VERSION", "1", 1);
    set_video_mode(SDL_OPENGL);
    CHECK(stub_attr[PROFILE_MASK] == PROFILE_ES);
    CHECK(stub_attr[MAJOR] == 1);
    CHECK(stub_attr[MINOR] == 1);
    CHECK(stub_render_driver[0] == 0);
    CHECK(stub_mode_flags & SDL_OPENGL);
}

// An SDL 1.2 event as sdl12-compat fills it: type, which, button, state, x, y.
static void queue_event(unsigned char type, unsigned char which, unsigned x, unsigned y)
{
    memset(stub_event, 0, sizeof stub_event);
    stub_event[0] = type;
    stub_event[1] = which;
    stub_event[2] = 1;
    stub_event[4] = (unsigned char)x;
    stub_event[5] = (unsigned char)(x >> 8);
    stub_event[6] = (unsigned char)y;
    stub_event[7] = (unsigned char)(y >> 8);
    stub_event_pending = 1;
}

// A touch arrives with SDL2's SDL_TOUCH_MOUSEID in "which" (255 once cut to a
// byte); Palm's SDL said finger 0, and Hero of Sparta drops anything else.
static void touch_is_finger_zero(void)
{
    static const unsigned char mouse[] = { 4, 5, 6 };  // motion, button down, up
    unsigned char ev[64];
    for (size_t i = 0; i < sizeof mouse; i++) {
        queue_event(mouse[i], 255, 300, 470);
        CHECK(SDL_PollEvent(ev) == 1);
        CHECK(ev[0] == mouse[i] && ev[1] == 0 && ev[2] == 1);
        CHECK((ev[4] | ev[5] << 8) == 300 && (ev[6] | ev[7] << 8) == 470);
        queue_event(mouse[i], 255, 300, 470);
        CHECK(SDL_WaitEvent(ev) == 1);
        CHECK(ev[0] == mouse[i] && ev[1] == 0);
    }
    queue_event(2, 3, 0, 0);                            // key down: "which" is the keyboard
    CHECK(SDL_PollEvent(ev) == 1 && ev[1] == 3);
    queue_event(1, 1, 0, 0);                            // active event: "which" is "gain"
    CHECK(SDL_PollEvent(ev) == 1 && ev[1] == 1);
    CHECK(SDL_PollEvent(ev) == 0);
    queue_event(5, 255, 0, 0);
    CHECK(SDL_PollEvent(NULL) == 1);                    // only asks whether there is one
}

// Palm's multi-touch call must map the pointer into the game's space like
// SDL_GetMouseState does: Atlantis Sky Patrol reads its taps only through it.
static void multi_mouse_is_mapped(void)
{
    pdkshim_mode_w = 720;
    pdkshim_mode_h = 1612;
    pdkshim_mode_gl = 1;
    stub_mouse_x = 429;
    stub_mouse_y = 710;
    stub_mouse_buttons = 1;
    int x = -1, y = -1;
    CHECK(SDL_GetMultiMouseState(0, &x, &y) == 1);
    CHECK(x == 429 && y == 823);
    x = y = -1;
    CHECK(SDL_GetMouseState(&x, &y) == 1 && x == 429 && y == 823);
    x = y = -1;
    CHECK(SDL_GetMultiMouseState(1, &x, &y) == 0 && x == 0 && y == 0);  // one pointer
    CHECK(SDL_GetMultiMouseState(0, NULL, NULL) == 1);
}

// A software title's surface is scaled to the window by sdl12-compat, which
// gives the pointer in the surface's pixels: the shim leaves it as it is.
static void software_pointer_left_to_sdl12compat(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    CHECK(SDL_SetVideoMode(800, 600, 16, 0) != NULL);
    CHECK(pdkshim_mode_gl == 0);
    stub_mouse_x = 120;
    stub_mouse_y = 75;
    stub_mouse_buttons = 1;
    int x = -1, y = -1;
    CHECK(SDL_GetMouseState(&x, &y) == 1 && x == 120 && y == 75);
    x = y = -1;
    CHECK(SDL_GetMultiMouseState(0, &x, &y) == 1 && x == 120 && y == 75);
    unsigned char ev[64];
    queue_event(5, 255, 120, 75);                       // button down
    CHECK(SDL_PollEvent(ev) == 1);
    CHECK((ev[4] | ev[5] << 8) == 120 && (ev[6] | ev[7] << 8) == 75);
}

// A software mode wider than the panel is scaled down whole, not clamped.
static void oversized_software_mode_scaled(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    CHECK(SDL_SetVideoMode(800, 600, 16, 0) != NULL);
    CHECK(stub_mode_calls == 1);
    CHECK(stub_mode_w == 800 && stub_mode_h == 600);
    CHECK(stub_mode_flags & SDL_FULLSCREEN);
    CHECK(pdkshim_mode_w == 800 && pdkshim_mode_h == 600);
}

// ...and clamped to the panel only if SDL refuses that.
static void oversized_software_mode_clamped_on_failure(void)
{
    stub_reset();
    stub_mode_fail = 1;
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    CHECK(SDL_SetVideoMode(1920, 2000, 16, 0) != NULL);
    CHECK(stub_mode_calls == 2);
    CHECK(stub_mode_w == 720 && stub_mode_h == 1612);
    CHECK(pdkshim_mode_w == 720 && pdkshim_mode_h == 1612);
}

// A software title asking for the native screen gets the screen of the one
// device it was made for, scaled to the panel...
static void native_request_gets_its_device_screen(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    setenv("PDK_DEVICES", "101", 1);
    CHECK(SDL_SetVideoMode(0, 0, 32, 0) != NULL);
    CHECK(stub_mode_w == 320 && stub_mode_h == 480);
    CHECK(stub_mode_flags & SDL_FULLSCREEN);
    CHECK(pdkshim_mode_w == 320 && pdkshim_mode_h == 480);
}

// ...and the panel when that is not known.
static void native_request_gets_the_panel(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    unsetenv("PDK_DEVICES");
    unsetenv("PDK_ART_SCREEN");
    CHECK(SDL_SetVideoMode(0, 0, 32, 0) != NULL);
    CHECK(stub_mode_w == 720 && stub_mode_h == 1612);
    CHECK(!(stub_mode_flags & SDL_FULLSCREEN));
}

// A title made for one device is told that device's screen when it asks SDL,
// with the rest of what SDL says kept...
static void video_info_tells_the_device_screen(void)
{
    stub_reset();
    setenv("PDK_DEVICES", "101", 1);
    unsetenv("PDK_GL_NO_OFFSCREEN");
    const videoinfo *vi = SDL_GetVideoInfo();
    CHECK(vi && vi->current_w == 320 && vi->current_h == 480);
    CHECK(vi && vi->flags == stub_vi.flags && vi->vfmt == stub_vi.vfmt);
    CHECK(stub_vi.current_w == 720 && stub_vi.current_h == 1612);  // sdl12-compat's own untouched
}

// ...and any other title, or one with the offscreen frame turned off, what SDL says.
static void video_info_passed_through(void)
{
    stub_reset();
    unsetenv("PDK_DEVICES");
    unsetenv("PDK_ART_SCREEN");
    CHECK(SDL_GetVideoInfo() == &stub_vi);
    setenv("PDK_DEVICES", "101", 1);
    setenv("PDK_GL_NO_OFFSCREEN", "1", 1);
    CHECK(SDL_GetVideoInfo() == &stub_vi);
    unsetenv("PDK_GL_NO_OFFSCREEN");
}

// A GLES 2 title, with no GLES 1 shim to draw its frame, gets one from
// libgles2frame: the size it asked for, a window the display's size, the frame
// presented at each swap and touches mapped through it.
static void gles2_title_gets_its_frame(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    unsetenv("PDK_DEVICES");
    unsetenv("PDK_ART_SCREEN");
    SDL_GL_SwapBuffers();                              // a swap before the mode-set
    CHECK(gl2_presents == 0);
    const surface_head *s = (const surface_head *)SDL_SetVideoMode(1024, 768, 16, SDL_OPENGL);
    CHECK(s != NULL);
    CHECK(gl2_w == 1024 && gl2_h == 768);
    CHECK(s && s->w == 1024 && s->h == 768);           // what it draws into
    CHECK(stub_mode_w == 720 && stub_mode_h == 1612);  // the window
    SDL_GL_SwapBuffers();
    CHECK(gl2_presents == 1);
    stub_mouse_x = 100;
    stub_mouse_y = 200;
    stub_mouse_buttons = 1;
    int x = -1, y = -1;
    CHECK(SDL_GetMouseState(&x, &y) == 1 && x == 200 && y == 400);
}

// When it declines, nothing is presented through it, nor touches mapped.
static void gles2_frame_declined(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    gl2_take = 0;
    CHECK(SDL_SetVideoMode(1024, 768, 16, SDL_OPENGL) != NULL);
    CHECK(gl2_w == 1024 && gl2_h == 768);
    SDL_GL_SwapBuffers();
    CHECK(gl2_presents == 0);
    stub_mouse_x = 100;
    stub_mouse_y = 278;
    stub_mouse_buttons = 1;
    int x = -1, y = -1;
    CHECK(SDL_GetMouseState(&x, &y) == 1 && x == 100 && y == 322);  // GLES 1's mapping
}

// A stub of the test's own, by path: a sanitizer's dlopen does not search the
// test's own RUNPATH.
static void *load_stub(const char *rel, int mode)
{
    char path[4096];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 64);
    if (n <= 0)
        return NULL;
    path[n] = '\0';
    char *slash = strrchr(path, '/');
    if (!slash)
        return NULL;
    snprintf(slash, sizeof(path) - (size_t)(slash - path), "/shimtest/%s", rel);
    return dlopen(path, mode);
}

// The GLES 2 frame's GL wrapper (libgles2frame's, here the test's own).
void glBindFramebuffer(unsigned target, unsigned fb);
void glBindFramebuffer(unsigned target, unsigned fb) { (void)target; (void)fb; }
// and one the GLES 1 shim wraps too
void glViewport(int x, int y, int w, int h);
void glViewport(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }

static int *local_int(void *h, const char *name)
{
    return h ? (int *)dlsym(h, name) : NULL;
}

// A GL mode-set before the title loads its GLES 1 shim: the frame is begun at
// its next swap, once the shim is there, with what the title asked for.
static void late_frame_begun(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    gl2_take = 0;
    const surface_head *s = (const surface_head *)SDL_SetVideoMode(1024, 768, 16, SDL_OPENGL);
    CHECK(s != NULL);
    CHECK(gl2_w == 1024 && gl2_h == 768);           // GLES 2's asked, and declined
    SDL_GL_SwapBuffers();                           // no shim yet: nothing to begin
    void *gl1 = load_stub("gl1local/libGLES_CM.so", RTLD_NOW | RTLD_LOCAL);
    CHECK(gl1 != NULL);
    CHECK(dlsym(RTLD_DEFAULT, "pdk_gl_begin") == NULL);   // out of the global scope
    int *calls = local_int(gl1, "stub_begin_calls"), *presents = local_int(gl1, "stub_present_calls");
    CHECK(calls && *calls == 0);
    SDL_GL_SwapBuffers();
    CHECK(calls && *calls == 1);
    CHECK(*local_int(gl1, "stub_begin_w") == 1024 && *local_int(gl1, "stub_begin_h") == 768);
    CHECK(s && s->w == 1024 && s->h == 768);       // what it draws into now
    CHECK(presents && *presents == 1);              // presented from that swap on
    SDL_GL_SwapBuffers();
    CHECK(calls && *calls == 1);                    // begun once
    CHECK(presents && *presents == 2);
    CHECK(gl2_presents == 0);
    // and its touches mapped through it
    stub_mouse_x = 10;
    stub_mouse_y = 20;
    stub_mouse_buttons = 1;
    int x = -1, y = -1;
    CHECK(SDL_GetMouseState(&x, &y) == 1 && x == 30 && y == 60);
}

static void video_mode_1024x768(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    CHECK(SDL_SetVideoMode(1024, 768, 16, SDL_OPENGL) != NULL);
}

// One that declines then is asked once only, and the title keeps the window.
static void late_frame_declined(void)
{
    gl2_take = 0;
    video_mode_1024x768();
    void *gl1 = load_stub("gl1local/libGLES_CM.so", RTLD_NOW | RTLD_LOCAL);
    int *take = local_int(gl1, "stub_begin_take"), *calls = local_int(gl1, "stub_begin_calls");
    CHECK(take && calls);
    if (!take || !calls)
        return;
    *take = 0;
    SDL_GL_SwapBuffers();
    CHECK(*calls == 1);
    SDL_GL_SwapBuffers();
    CHECK(*calls == 1);
    int x = -1, y = -1;
    stub_mouse_x = 10;
    stub_mouse_y = 20;
    (void)SDL_GetMouseState(&x, &y);
    CHECK(x != 30);                                 // not mapped through it
}

// It is looked for at the first swaps only.
static void late_frame_first_swaps_only(void)
{
    gl2_take = 0;
    video_mode_1024x768();
    for (int i = 0; i < 120; i++)
        SDL_GL_SwapBuffers();
    void *gl1 = load_stub("gl1local/libGLES_CM.so", RTLD_NOW | RTLD_LOCAL);
    int *calls = local_int(gl1, "stub_begin_calls");
    SDL_GL_SwapBuffers();
    CHECK(calls && *calls == 0);
}

// Nor once GLES 2's frame has taken the title at its mode-set, even after one
// that it declined.
static void late_frame_not_after_gles2(void)
{
    gl2_take = 0;
    video_mode_1024x768();
    gl2_take = 1;
    video_mode_1024x768();
    void *gl1 = load_stub("gl1local/libGLES_CM.so", RTLD_NOW | RTLD_LOCAL);
    int *calls = local_int(gl1, "stub_begin_calls");
    SDL_GL_SwapBuffers();
    CHECK(calls && *calls == 0);
    CHECK(gl2_presents == 1);
}

// Loaded before the mode-set, out of the global scope, it is found there.
static void local_gles1_found_at_mode_set(void)
{
    void *gl1 = load_stub("gl1local/libGLES_CM.so", RTLD_NOW | RTLD_LOCAL);
    int *calls = local_int(gl1, "stub_begin_calls"), *presents = local_int(gl1, "stub_present_calls");
    gl2_take = 1;
    video_mode_1024x768();
    CHECK(calls && *calls == 1);
    CHECK(gl2_w == 0);                              // GLES 2's not asked
    SDL_GL_SwapBuffers();
    CHECK(calls && *calls == 1);
    CHECK(presents && *presents == 1);
    CHECK(gl2_presents == 0);
}

// One found at the mode-set that declines is not asked again at a swap.
static void local_gles1_declining_at_mode_set(void)
{
    void *gl1 = load_stub("gl1local/libGLES_CM.so", RTLD_NOW | RTLD_LOCAL);
    int *calls = local_int(gl1, "stub_begin_calls"), *take = local_int(gl1, "stub_begin_take");
    CHECK(calls && take);
    if (!calls || !take)
        return;
    *take = 0;
    gl2_take = 1;
    video_mode_1024x768();
    CHECK(*calls == 1);
    CHECK(gl2_w == 1024);                           // GLES 2's takes it
    *take = 1;
    SDL_GL_SwapBuffers();
    CHECK(*calls == 1);
    CHECK(gl2_presents == 1);
}

// A title taking its GL functions from SDL_GL_GetProcAddress gets the GLES 1
// shim's wrappers first, then the GLES 2 frame's, and SDL's for anything else.
static void proc_address_gets_the_wrappers(void)
{
    stub_reset();
    void *own_vp = dlsym(RTLD_DEFAULT, "glViewport");
    CHECK(SDL_GL_GetProcAddress("glViewport") == own_vp);                // the GLES 2 frame's
    CHECK(SDL_GL_GetProcAddress("pdk_gl2_present") == &stub_real_proc);  // not a GL name
    void *own = dlsym(RTLD_DEFAULT, "glBindFramebuffer");
    CHECK(own != NULL);
    CHECK(SDL_GL_GetProcAddress("glBindFramebuffer") == own);            // the GLES 2 frame's
    CHECK(dlsym(RTLD_DEFAULT, "glDrawArrays") != NULL);
    CHECK(SDL_GL_GetProcAddress("glDrawArrays") == &stub_real_proc);     // nobody's wrapper
    CHECK(SDL_GL_GetProcAddress("eglSwapBuffers") == &stub_real_proc);   // not a gl name
    void *gl1 = load_stub("gl1local/libGLES_CM.so", RTLD_NOW | RTLD_LOCAL);
    CHECK(gl1 != NULL);
    void *vp = gl1 ? dlsym(gl1, "glViewport") : NULL;
    CHECK(vp != NULL);
    CHECK(vp != own_vp);
    CHECK(SDL_GL_GetProcAddress("glViewport") == vp);                    // the GLES 1 shim's first
    CHECK(SDL_GLES_GetProcAddress("glViewport") == vp);                  // Palm's name too
    CHECK(SDL_GL_GetProcAddress("glBindFramebuffer") == own);
    CHECK(SDL_GL_GetProcAddress("glDrawArrays") == &stub_real_proc);
    CHECK(SDL_GL_GetProcAddress(NULL) == NULL);
}

// A title with a GLES 1 shim that declines (it draws with GLES 2) gets the
// GLES 2 frame.
static void gles1_declines_gles2_takes(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    // by path: a sanitizer's dlopen does not search the test's own RUNPATH
    char path[4096];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 32);
    CHECK(n > 0);
    path[n > 0 ? n : 0] = '\0';
    char *slash = strrchr(path, '/');
    if (slash) snprintf(slash, sizeof(path) - (size_t)(slash - path), "/shimtest/libgl1stub.so");
    void *gl1 = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    CHECK(gl1 != NULL);
    const int *gl1_calls = gl1 ? dlsym(gl1, "stub_gl1_calls") : NULL;
    CHECK(SDL_SetVideoMode(800, 480, 16, SDL_OPENGL) != NULL);
    CHECK(gl1_calls && *gl1_calls == 1);               // asked first
    CHECK(gl2_w == 800 && gl2_h == 480);
    SDL_GL_SwapBuffers();
    CHECK(gl2_presents == 1);
}

// A mode that fits is not retried when SDL fails it.
static void fitting_mode_failure_returned(void)
{
    stub_reset();
    stub_mode_fail = 1;
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    CHECK(SDL_SetVideoMode(320, 480, 16, 0) == NULL);
    CHECK(stub_mode_calls == 1);
}

// A title's event filter gets touches fixed like SDL_PollEvent's, and the
// event in the queue is left as sdl12-compat put it.
typedef int (*filter_fn)(const void *);
void SDL_SetEventFilter(filter_fn f);
filter_fn SDL_GetEventFilter(void);
int stub_filter_set(void);
int stub_run_filter(void);
static unsigned char filtered[12];
static const void *filtered_at;
static int filter_calls, filter_keep;
static int title_filter(const void *ev)
{
    filtered_at = ev;
    memcpy(filtered, ev, sizeof filtered);
    filter_calls++;
    return filter_keep;
}

static void filter_gets_fixed_touches(void)
{
    pdkshim_mode_w = 720;
    pdkshim_mode_h = 1612;
    pdkshim_mode_gl = 1;
    stub_mouse_x = 429;
    stub_mouse_y = 710;
    SDL_SetEventFilter(title_filter);
    CHECK(stub_filter_set());
    CHECK(SDL_GetEventFilter() == title_filter);

    queue_event(5, 255, 300, 470);                      // button down
    filter_keep = 0;
    CHECK(stub_run_filter() == 0);                      // the title's answer
    CHECK(filter_calls == 1);
    CHECK(filtered[0] == 5 && filtered[1] == 0);        // finger 0
    CHECK((filtered[4] | filtered[5] << 8) == 429 && (filtered[6] | filtered[7] << 8) == 823);
    CHECK(stub_event[1] == 255);                        // the queued event untouched
    CHECK((stub_event[4] | stub_event[5] << 8) == 300);

    queue_event(2, 3, 0, 0);                            // key down: passed as it is
    filter_keep = 1;
    CHECK(stub_run_filter() == 1);
    CHECK(filter_calls == 2 && filtered[0] == 2 && filtered[1] == 3);
    CHECK(filtered_at == stub_event);                   // the whole event, not a copy

    SDL_SetEventFilter(NULL);
    CHECK(!stub_filter_set());
    CHECK(SDL_GetEventFilter() == NULL);
}

// A title that hides the cursor is told it is hidden, but sdl12-compat keeps
// it shown, so a fullscreen title is not put in relative mouse mode.
static void hidden_cursor_kept_from_sdl12compat(void)
{
    unsetenv("PDK_RELATIVE_MOUSE");
    CHECK(SDL_ShowCursor(-1) == 1);                 // a query changes nothing
    CHECK(stub_cursor_calls == 0);
    CHECK(SDL_ShowCursor(0) == 1);                  // was shown
    CHECK(stub_cursor_shown == 1 && stub_cursor_calls == 1);
    CHECK(SDL_ShowCursor(-1) == 0);                 // hidden, as far as the title knows
    CHECK(SDL_ShowCursor(0) == 0);
    CHECK(SDL_ShowCursor(1) == 0);
    CHECK(SDL_ShowCursor(-1) == 1);
    CHECK(stub_cursor_shown == 1);
}

static void relative_mouse_on_request(void)
{
    setenv("PDK_RELATIVE_MOUSE", "1", 1);
    CHECK(SDL_ShowCursor(0) == 1);
    CHECK(stub_cursor_shown == 0);                  // passed on
    CHECK(SDL_ShowCursor(-1) == 0);
    setenv("PDK_RELATIVE_MOUSE", "0", 1);           // 0 is off
    CHECK(SDL_ShowCursor(1) == 1);
    CHECK(stub_cursor_shown == 1);                  // shown again
    CHECK(SDL_ShowCursor(0) == 1);
    CHECK(stub_cursor_shown == 1);                  // and the hide kept back
}

static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    if (pid == 0) {
        test();
        fflush(stdout);
        _exit(failures ? 1 : 0);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("FAIL %s\n", name);
        return 1;
    }
    printf("ok   %s\n", name);
    return 0;
}

int main(void)
{
    int failed = 0;
    failed += run("software surface gets GLES 2 and its renderer",
                  software_surface_gets_gles2_and_its_renderer);
    failed += run("a renderer from pdk.env is kept", renderer_from_pdk_env_is_kept);
    failed += run("PDK_NO_GLES leaves SDL2 alone", no_gles_leaves_sdl2_alone);
    failed += run("a GL title gets its profile but no renderer",
                  gl_title_gets_its_profile_but_no_renderer);
    failed += run("a touch is finger 0", touch_is_finger_zero);
    failed += run("multi-touch point 0 is mapped like the mouse", multi_mouse_is_mapped);
    failed += run("a software title's pointer is left to sdl12-compat",
                  software_pointer_left_to_sdl12compat);
    failed += run("an oversized software mode is scaled down whole", oversized_software_mode_scaled);
    failed += run("an oversized software mode is clamped if SDL refuses it",
                  oversized_software_mode_clamped_on_failure);
    failed += run("a fitting mode SDL refuses is not retried", fitting_mode_failure_returned);
    failed += run("a native request gets its device's screen", native_request_gets_its_device_screen);
    failed += run("a native request gets the panel otherwise", native_request_gets_the_panel);
    failed += run("a title's event filter gets touches fixed", filter_gets_fixed_touches);
    failed += run("video info tells a device title its screen", video_info_tells_the_device_screen);
    failed += run("video info passed through otherwise", video_info_passed_through);
    failed += run("a GLES 2 title gets its frame", gles2_title_gets_its_frame);
    failed += run("a declined GLES 2 frame is left alone", gles2_frame_declined);
    failed += run("GLES 2's frame when GLES 1's declines", gles1_declines_gles2_takes);
    failed += run("a hidden cursor is kept from sdl12-compat", hidden_cursor_kept_from_sdl12compat);
    failed += run("a frame begun at a swap once the GLES 1 shim is loaded", late_frame_begun);
    failed += run("a late frame that declines is asked once", late_frame_declined);
    failed += run("a late frame is looked for at the first swaps only", late_frame_first_swaps_only);
    failed += run("no late frame once GLES 2's took the title", late_frame_not_after_gles2);
    failed += run("a GLES 1 shim out of the global scope found at the mode-set",
                  local_gles1_found_at_mode_set);
    failed += run("one that declines there is not asked at a swap", local_gles1_declining_at_mode_set);
    failed += run("SDL_GL_GetProcAddress gives the shims' wrappers", proc_address_gets_the_wrappers);
    failed += run("PDK_RELATIVE_MOUSE passes the hide on", relative_mouse_on_request);
    printf("%s\n", failed ? "FAILED" : "all passed");
    return failed != 0;
}
