// Host tests for the GL setup src/sdl_webos_shim.c does in SDL_SetVideoMode:
// which OpenGL ES profile it asks SDL2 for, and which renderer, for GL titles
// and for titles that draw into a software surface. The shim is linked as a
// library in front of tests/sdl2_stub.c, as it sits in front of sdl12-compat
// and SDL2 on a device. Each case runs in its own process, since the shim keeps
// its state in statics and the environment.
//
//   make test

#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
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
int SDL_PeepEvents(void *events, int numevents, int action, uint32_t mask);
extern int stub_peep_size;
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
int stub_ctx_here(void), stub_ctx_taken(void), stub_hold_ctx(int hold);
extern int stub_mode_had_ctx;
static int gl2_presents_no_ctx;          // presents on a thread without the context
void pdk_gl2_present(void);
void pdk_gl2_present(void)
{
    gl2_presents++;
    if (!stub_ctx_here())
        gl2_presents_no_ctx++;
}
int pdk_gl2_map_point(int wx, int wy, int *fx, int *fy);
int pdk_gl2_map_point(int wx, int wy, int *fx, int *fy)
{
    *fx = wx * 2;
    *fy = wy * 2;
    return 1;
}
void SDL_GL_SwapBuffers(void);
typedef struct { uint32_t flags; void *format; int w, h; } surface_head;  // the shim's SDL_Surface

// How either GLES shim's frame is turned on the card, and its size there:
// the size only while frame_size_on, so that the other tests scale motion by
// the display as before.
static int frame_turn_now, frame_size_on, frame_size_w, frame_size_h;
int pdk_gl_frame_turn(void);
int pdk_gl_frame_turn(void) { return frame_turn_now; }
int pdk_gl2_frame_turn(void);
int pdk_gl2_frame_turn(void) { return frame_turn_now; }
int pdk_gl_frame_size(int *w, int *h);
int pdk_gl_frame_size(int *w, int *h)
{
    if (!frame_size_on) return 0;
    *w = frame_size_w;
    *h = frame_size_h;
    return 1;
}
int pdk_gl2_frame_size(int *w, int *h);
int pdk_gl2_frame_size(int *w, int *h) { return pdk_gl_frame_size(w, h); }
int SDL_WebOsHookSetOrientation(int orientation);
int pdk_sdl_orientation(void);

// libgles2frame's upload: a copy of what it was handed, while gl2_upload_ok
static int gl2_upload_ok = 1, gl2_uploads, gl2_up_w, gl2_up_h;
static unsigned char gl2_up_first[4], gl2_up_last[4];   // the first and last pixels
int pdk_gl2_upload(const void *rgba, int w, int h);
int pdk_gl2_upload(const void *rgba, int w, int h)
{
    gl2_uploads++;
    gl2_up_w = w;
    gl2_up_h = h;
    memcpy(gl2_up_first, rgba, 4);
    memcpy(gl2_up_last, (const unsigned char *)rgba + ((size_t)w * (size_t)h - 1) * 4, 4);
    return gl2_upload_ok && stub_ctx_here();     // libgles2frame's needs the context here
}

// sdl12-compat's surfaces and screen calls (sdl12_stub.c)
typedef struct { uint8_t r, g, b, unused; } color;
typedef struct { int ncolors; color *colors; } palette;
typedef struct {
    palette *palette;
    uint8_t bits, bytes, rloss, gloss, bloss, aloss, rshift, gshift, bshift, ashift;
    uint32_t rmask, gmask, bmask, amask, colorkey;
    uint8_t alpha;
} pixel_format;
typedef struct {
    uint32_t flags;
    pixel_format *format;
    int w, h;
    uint16_t pitch;
    void *pixels;
} screen_surface;
extern int stub_surfaces_made, stub_surfaces_freed, stub_create_fail;
extern int stub_flips, stub_updates, stub_swaps, stub_display_formats, stub_palette_flags;
extern int stub_callocs, stub_frees;      // SDL2's allocator
extern size_t stub_calloc_bytes;
extern void *stub_gl_pixels;             // pixels sdl12-compat gives the next GL screen
extern const pixel_format *stub_converted_to;
extern uint32_t stub_converted_flags;
extern void *stub_video_surface;
struct SDL_Surface *SDL_GetVideoSurface(void);
int SDL_Flip(struct SDL_Surface *s);
void SDL_UpdateRect(struct SDL_Surface *s, int32_t x, int32_t y, uint32_t w, uint32_t h);
void SDL_UpdateRects(struct SDL_Surface *s, int n, void *rects);
int SDL_SetPalette(struct SDL_Surface *s, int flags, const color *colors, int first, int n);
int SDL_SetColors(struct SDL_Surface *s, const color *colors, int first, int n);
struct SDL_Surface *SDL_DisplayFormat(struct SDL_Surface *s);
struct SDL_Surface *SDL_CreateRGBSurface(uint32_t flags, int w, int h, int bpp, uint32_t r,
                                         uint32_t g, uint32_t b, uint32_t a);
void SDL_FreeSurface(struct SDL_Surface *s);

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
    setenv("PDK_SW_NO_FRAME", "1", 1);      // turned, it would be mapped through the frame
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

// A software mode wider than the panel is scaled down whole, not clamped
// (here without the frame a landscape one gets now).
static void oversized_software_mode_scaled(void)
{
    stub_reset();
    setenv("PDK_SW_NO_FRAME", "1", 1);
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

// A motion as sdl12-compat queues it, with its own xrel,yrel.
static void queue_motion(int xrel, int yrel)
{
    queue_event(4, 255, 0, 0);
    const unsigned xr = (unsigned)xrel, yr = (unsigned)yrel;
    stub_event[8] = (unsigned char)(xr & 0xff);
    stub_event[9] = (unsigned char)((xr >> 8) & 0xff);
    stub_event[10] = (unsigned char)(yr & 0xff);
    stub_event[11] = (unsigned char)((yr >> 8) & 0xff);
}

static int rel_is(const unsigned char *ev, int xrel, int yrel)
{
    const short xr = (short)(ev[8] | ev[9] << 8), yr = (short)(ev[10] | ev[11] << 8);
    return xr == xrel && yr == yrel;
}

// The pointer, mapped, at window position wx,wy
static void pointer_at(int wx, int wy, int *x, int *y)
{
    stub_mouse_x = wx;
    stub_mouse_y = wy;
    CHECK(SDL_GetMouseState(x, y) == 1);
}

// A motion's xrel,yrel lead from the last mouse event the title took to its
// x,y, as Palm's SDL gave them: Art of Glow finds the stroke a motion
// continues at x - xrel, y - yrel. A peek, or a filter that keeps the event
// queued, has not taken it; a filter that drops it has.
static void motion_rel_from_last_taken(void)
{
    pdkshim_mode_w = 720;
    pdkshim_mode_h = 1612;
    pdkshim_mode_gl = 1;
    stub_mouse_buttons = 1;
    unsetenv("PDK_RELATIVE_MOUSE");
    unsetenv("PDK_NO_INPUT_SCALE");
    unsigned char ev[64];
    int x[6], y[6];

    pointer_at(429, 710, &x[0], &y[0]);
    queue_event(5, 255, 0, 0);                          // the finger down
    CHECK(SDL_PollEvent(ev) == 1 && (ev[4] | ev[5] << 8) == x[0]);
    pointer_at(449, 760, &x[1], &y[1]);
    CHECK(x[1] != x[0] && y[1] != y[0]);
    queue_motion(99, -99);
    CHECK(SDL_PollEvent(ev) == 1 && ev[0] == 4);
    CHECK((ev[4] | ev[5] << 8) == x[1] && (ev[6] | ev[7] << 8) == y[1]);
    CHECK(rel_is(ev, x[1] - x[0], y[1] - y[0]));
    queue_motion(5, 5);                                 // queued before the pointer got here
    CHECK(SDL_WaitEvent(ev) == 1 && rel_is(ev, 0, 0));
    int wx, wy;                                         // taken by SDL_WaitEvent too
    pointer_at(459, 780, &wx, &wy);
    queue_motion(1, 1);
    CHECK(SDL_WaitEvent(ev) == 1 && rel_is(ev, wx - x[1], wy - y[1]));
    x[1] = wx;
    y[1] = wy;

    const int size = (int)(sizeof(void *) == 8 ? 24 : 20);
    stub_peep_size = size;
    pointer_at(469, 800, &x[2], &y[2]);
    queue_motion(1, 1);
    CHECK(SDL_PeepEvents(ev, 1, 1, 0xffffffffu) == 1);  // a peek
    CHECK(rel_is(ev, x[2] - x[1], y[2] - y[1]));
    CHECK(SDL_PeepEvents(ev, 1, 2, 0xffffffffu) == 1);  // then taken
    CHECK(rel_is(ev, x[2] - x[1], y[2] - y[1]));
    stub_peep_size = 20;

    SDL_SetEventFilter(title_filter);
    pointer_at(489, 840, &x[3], &y[3]);
    queue_motion(1, 1);
    filter_keep = 1;                                    // kept: polled later
    CHECK(stub_run_filter() == 1 && rel_is(filtered, x[3] - x[2], y[3] - y[2]));
    CHECK(SDL_PollEvent(ev) == 1 && rel_is(ev, x[3] - x[2], y[3] - y[2]));
    pointer_at(509, 880, &x[4], &y[4]);
    queue_motion(1, 1);
    filter_keep = 0;                                    // dropped: the filter took it
    CHECK(stub_run_filter() == 0 && rel_is(filtered, x[4] - x[3], y[4] - y[3]));
    stub_event_pending = 0;
    pointer_at(529, 920, &x[5], &y[5]);
    queue_motion(1, 1);
    CHECK(SDL_PollEvent(ev) == 1 && rel_is(ev, x[5] - x[4], y[5] - y[4]));
    SDL_SetEventFilter(NULL);

    // in relative mouse mode they are sdl12-compat's, scaled
    setenv("PDK_RELATIVE_MOUSE", "1", 1);
    queue_motion(40, 40);
    CHECK(SDL_PollEvent(ev) == 1 && !rel_is(ev, 0, 0));
    CHECK((short)(ev[8] | ev[9] << 8) > 0 && (short)(ev[10] | ev[11] << 8) > 0);
    unsetenv("PDK_RELATIVE_MOUSE");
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

// ------------------------------------------- the accelerometer as joystick 0
int SDL_NumJoysticks(void);
void *SDL_JoystickOpen(int i);
short SDL_JoystickGetAxis(void *j, int axis);
int SDL_JoystickNumAxes(void *j);
void SDL_JoystickClose(void *j);

// sensord's socket, in a directory of the test's own (SENSORFW_SOCKET_PATH);
// the D-Bus side is tests/dbus_stub.c, which gives session 7.
static char s_accel_dir[64], s_accel_sock[128];

static int sensord_up(void)
{
    snprintf(s_accel_dir, sizeof(s_accel_dir), "shim-accel.XXXXXX");
    char run_dir[96];
    if (!mkdtemp(s_accel_dir))
        return -1;
    snprintf(run_dir, sizeof(run_dir), "%s/run", s_accel_dir);
    snprintf(s_accel_sock, sizeof(s_accel_sock), "%s/sensord.sock", run_dir);
    setenv("SENSORFW_SOCKET_PATH", s_accel_dir, 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", s_accel_sock);
    if (mkdir(run_dir, 0700) != 0 || fd < 0 ||
        bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(fd, 2) != 0)
        return -1;
    return fd;
}

static void sensord_down(int fd)
{
    char run_dir[96];
    snprintf(run_dir, sizeof(run_dir), "%s/run", s_accel_dir);
    close(fd);
    unlink(s_accel_sock);
    rmdir(run_dir);
    rmdir(s_accel_dir);
}

// The tag, then one frame of one sample: x, y, z in milli-g.
static int send_sample(int fd, float x, float y, float z)
{
    unsigned char buf[1 + 4 + 24] = { 'T' };
    const uint32_t one = 1;
    memcpy(buf + 1, &one, 4);
    memcpy(buf + 5 + 8, &x, 4);
    memcpy(buf + 5 + 12, &y, 4);
    memcpy(buf + 5 + 16, &z, 4);
    return write(fd, buf, sizeof(buf)) == (ssize_t)sizeof(buf) ? 0 : -1;
}

// What the title reads from joystick 0 once sensord sent a reading; the axes
// of a level device before.
static void tilt(float x, float y, float z, short axes[3])
{
    const int listen_fd = sensord_up();
    CHECK(listen_fd >= 0);
    CHECK(SDL_NumJoysticks() == 1);
    void *j = SDL_JoystickOpen(0);
    CHECK(j != NULL && SDL_JoystickNumAxes(j) == 3);
    CHECK(SDL_JoystickOpen(1) == NULL);
    const int fd = accept(listen_fd, NULL, NULL);
    int32_t session = -1;
    CHECK(fd >= 0 && read(fd, &session, 4) == 4 && session == 7);
    CHECK(SDL_JoystickGetAxis(j, 0) == 0 && SDL_JoystickGetAxis(j, 1) == 0 && SDL_JoystickGetAxis(j, 2) == 0);
    CHECK(send_sample(fd, x, y, z) == 0);
    for (int i = 0; i < 3; i++)
        axes[i] = SDL_JoystickGetAxis(j, i);
    SDL_JoystickClose(j);
    char c;
    CHECK(read(fd, &c, 1) == 0);                    // the session is ended
    CHECK(SDL_JoystickGetAxis(j, 0) == 0);
    close(fd);
    sensord_down(listen_fd);
}

static void tilt_reaches_the_axes(void)
{
    unsetenv("PDK_ACCEL");
    unsetenv("PDK_ACCEL_FLIP");
    short a[3];
    tilt(250, 500, -1000, a);
    CHECK(a[0] == 8192 && a[1] == -16384 && a[2] == -32768);
}

static void tilt_flipped_on_request(void)
{
    unsetenv("PDK_ACCEL");
    setenv("PDK_ACCEL_FLIP", "xy", 1);
    short a[3];
    tilt(250, 500, -1000, a);
    CHECK(a[0] == -8192 && a[1] == 16384 && a[2] == -32768);
}

// A frame turned on the card turns the tilt with it: the title reads its own
// screen's axes. Top to the right the picture's x is the device's -y and its y
// the device's x; top to the left the other way. PDK_ACCEL_NO_TURN leaves them.
static void tilt_turned_with_the_frame(void)
{
    unsetenv("PDK_ACCEL");
    unsetenv("PDK_ACCEL_FLIP");
    unsetenv("PDK_ACCEL_NO_TURN");
    short a[3];
    frame_turn_now = 1;
    tilt(250, 500, -1000, a);
    CHECK(a[0] == -16384 && a[1] == -8192 && a[2] == -32768);
    frame_turn_now = 3;
    tilt(250, 500, -1000, a);
    CHECK(a[0] == 16384 && a[1] == 8192 && a[2] == -32768);
    setenv("PDK_ACCEL_NO_TURN", "1", 1);
    tilt(250, 500, -1000, a);
    CHECK(a[0] == 8192 && a[1] == -16384 && a[2] == -32768);
    unsetenv("PDK_ACCEL_NO_TURN");
    frame_turn_now = 0;
}

static void level_without_sensor(void)
{
    setenv("PDK_ACCEL", "0", 1);
    const int listen_fd = sensord_up();
    void *j = SDL_JoystickOpen(0);
    CHECK(j != NULL);
    int fd = -1;
    const int flags = fcntl(listen_fd, F_GETFL);
    CHECK(fcntl(listen_fd, F_SETFL, flags | O_NONBLOCK) == 0);
    fd = accept(listen_fd, NULL, NULL);
    CHECK(fd < 0);                                  // nobody connected
    CHECK(SDL_JoystickGetAxis(j, 0) == 0 && SDL_JoystickGetAxis(j, 1) == 0 && SDL_JoystickGetAxis(j, 2) == 0);
    SDL_JoystickClose(j);
    if (fd >= 0)
        close(fd);
    sensord_down(listen_fd);
    // no sensord at all: a joystick still, level
    unsetenv("PDK_ACCEL");
    setenv("SENSORFW_SOCKET_PATH", "shim-accel-none", 1);
    j = SDL_JoystickOpen(0);
    CHECK(j != NULL && SDL_JoystickGetAxis(j, 1) == 0);
    SDL_JoystickClose(j);
}

// A software title's landscape screen on the upright card: a GL window and
// the GLES 2 frame of a GL title, and a surface of its own to draw into, which
// is put into the frame at each flip.
static screen_surface *turned_software_screen(int w, int h, int bpp, uint32_t flags)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    unsetenv("PDK_DEVICES");
    unsetenv("PDK_ART_SCREEN");
    unsetenv("PDK_SW_NO_FRAME");
    unsetenv("SDL_RENDER_DRIVER");
    screen_surface *s = (screen_surface *)SDL_SetVideoMode(w, h, bpp, flags);
    // the mode-set's blank first frame (software_mode_set_shows_a_blank_frame)
    // is left out of the counts of the tests that flip
    gl2_uploads = gl2_presents = gl2_presents_no_ctx = stub_swaps = 0;
    return s;
}

// A GL screen has pixels, zeroed, as on webOS: Worms' loader clears its
// splash surface there. They come from SDL2's allocator, and sdl12-compat
// frees them at the next mode-set; a screen that has pixels keeps them.
static void gl_screen_has_pixels(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    unsetenv("PDK_DEVICES");
    unsetenv("PDK_ART_SCREEN");
    unsetenv("PDK_GLES_VERSION");
    screen_surface *s = (screen_surface *)SDL_SetVideoMode(720, 1612, 16, SDL_OPENGL);
    CHECK(s != NULL && s->pixels != NULL && stub_callocs == 1);
    if (!s || !s->pixels)
        return;
    CHECK(s->w == 720 && s->h == 1612 && s->pitch == 1440 && stub_calloc_bytes == 1440u * 1612u);
    const unsigned char *p = s->pixels;
    size_t nonzero = 0;
    for (size_t i = 0; i < (size_t)s->pitch * (size_t)s->h; i++)
        nonzero += p[i] != 0;
    CHECK(nonzero == 0);
    memset(s->pixels, 0xa5, (size_t)s->pitch * (size_t)s->h);   // all of it is the title's
    s = (screen_surface *)SDL_SetVideoMode(720, 1612, 16, SDL_OPENGL);
    CHECK(s && s->pixels && stub_frees == 1 && stub_callocs == 2);
    // pixels already there are the screen's own
    void *own = malloc(64);
    stub_gl_pixels = own;
    s = (screen_surface *)SDL_SetVideoMode(720, 1612, 16, SDL_OPENGL);
    CHECK(s && s->pixels == own && stub_callocs == 2 && stub_frees == 2);
    // a software title's screen is sdl12-compat's as it is
    unsetenv("PDK_SW_NO_FRAME");
    setenv("PDK_SW_NO_FRAME", "1", 1);
    CHECK(SDL_SetVideoMode(720, 1612, 16, 0) != NULL);
    CHECK(stub_callocs == 2);
    unsetenv("PDK_SW_NO_FRAME");
}

// A GL title drawing into its own 1024x768 framebuffer in a 720-wide window
// gets the pitch of its own width, and pixels for all of it.
static void framed_gl_screen_pixels_cover_its_width(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    unsetenv("PDK_DEVICES");
    unsetenv("PDK_ART_SCREEN");
    screen_surface *s = (screen_surface *)SDL_SetVideoMode(1024, 768, 16, SDL_OPENGL);
    CHECK(s != NULL && gl2_w == 1024 && gl2_h == 768);      // its own framebuffer
    CHECK(s && s->w == 1024 && s->h == 768 && s->pitch == 2048 && s->pixels != NULL);
    CHECK(stub_calloc_bytes == 2048u * 768u);
    if (s && s->pixels)
        memset(s->pixels, 0x5a, (size_t)s->pitch * (size_t)s->h);
    // a row wider than SDL 1.2's 16-bit pitch: no pixels, as sdl12-compat left it
    s = (screen_surface *)SDL_SetVideoMode(16384, 8, 32, SDL_OPENGL);
    CHECK(s && s->w == 16384 && s->pixels == NULL && stub_callocs == 1);
}

// The mode-set shows the first frame, blank, on its own thread, where
// llvmpipe compiles the frame's shaders: Smart Office flips from threads of
// its own on stacks too small for LLVM.
static void software_mode_set_shows_a_blank_frame(void)
{
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "720", 1);
    setenv("PDK_SCREEN_HEIGHT", "1612", 1);
    unsetenv("PDK_DEVICES");
    unsetenv("PDK_ART_SCREEN");
    unsetenv("PDK_SW_NO_FRAME");
    unsetenv("SDL_RENDER_DRIVER");
    gl2_uploads = gl2_presents = gl2_presents_no_ctx = stub_swaps = 0;
    memset(gl2_up_first, 0xff, sizeof(gl2_up_first));
    memset(gl2_up_last, 0xff, sizeof(gl2_up_last));
    screen_surface *s = (screen_surface *)SDL_SetVideoMode(1024, 768, 32, 0);
    CHECK(s != NULL);
    CHECK(gl2_uploads == 1 && gl2_up_w == 1024 && gl2_up_h == 768);
    CHECK(gl2_up_first[0] == 0 && gl2_up_first[1] == 0 && gl2_up_first[2] == 0);
    CHECK(gl2_up_last[0] == 0 && gl2_up_last[1] == 0 && gl2_up_last[2] == 0);
    CHECK(stub_swaps == 1 && gl2_presents == 1 && gl2_presents_no_ctx == 0);
    CHECK(!stub_ctx_taken());                             // let go after it all the same
}

static void landscape_software_screen_framed(void)
{
    screen_surface *s = turned_software_screen(1024, 768, 8, SDL_FULLSCREEN);
    CHECK(s != NULL && s != stub_video_surface);
    CHECK(s && s->w == 1024 && s->h == 768 && s->format->bits == 8);
    // no masks: sdl12-compat would take them for a colour ramp, and the title
    // would see masks on its 8-bit screen that SDL 1.2 never gave it
    CHECK(s && s->format->rmask == 0 && s->format->gmask == 0 && s->format->bmask == 0);
    CHECK(stub_mode_calls == 1);
    CHECK(stub_mode_flags & SDL_OPENGL);                  // a GL window...
    CHECK(!(stub_mode_flags & SDL_FULLSCREEN));
    CHECK(stub_mode_w == 720 && stub_mode_h == 1612);     // ...at the panel's size
    CHECK(stub_attr[PROFILE_MASK] == PROFILE_ES && stub_attr[MAJOR] == 2);
    CHECK(gl2_w == 1024 && gl2_h == 768);
    CHECK(pdkshim_mode_w == 1024 && pdkshim_mode_h == 768 && pdkshim_mode_gl == 1);
    CHECK((void *)SDL_GetVideoSurface() == (void *)s);
    // each depth in SDL 1.2's masks for it
    s = turned_software_screen(800, 600, 16, 0);
    CHECK(s && s->format->bits == 16 && s->format->rmask == 0xF800 && s->format->gmask == 0x07E0);
    s = turned_software_screen(800, 600, 15, 0);
    CHECK(s && s->format->bits == 15 && s->format->rmask == 0x7C00);
    s = turned_software_screen(800, 600, 24, 0);
    CHECK(s && s->format->bits == 24 && s->format->rmask == 0xFF0000);
    s = turned_software_screen(800, 600, 0, 0);
    CHECK(s && s->format->bits == 32 && s->format->bmask == 0xFF);
    s = turned_software_screen(800, 600, 12, 0);          // no such depth: 32
    CHECK(s && s->format->bits == 32 && s->format->rmask == 0xFF0000);
}

// A flip, an update of a part and of several put the whole screen into the
// frame, through its palette, and swap; a flip of another surface is sdl12-compat's.
static void software_flip_fills_the_frame(void)
{
    screen_surface *s = turned_software_screen(1024, 768, 8, 0);
    CHECK(s != NULL);
    if (!s) return;
    const color pal[2] = { { 10, 20, 30, 0 }, { 200, 100, 50, 0 } };
    CHECK(SDL_SetColors((struct SDL_Surface *)s, pal, 0, 2) == 1);
    CHECK(stub_palette_flags == 3);
    CHECK(gl2_uploads == 1 && stub_swaps == 1);           // shown at once
    unsigned char *px = s->pixels;
    px[0] = 1;                                            // top left
    px[(size_t)s->pitch * 767 + 1023] = 0;                // bottom right
    CHECK(SDL_Flip((struct SDL_Surface *)s) == 0);
    CHECK(gl2_uploads == 2 && gl2_up_w == 1024 && gl2_up_h == 768);
    // bottom row first: the frame's first pixel is the bottom left, its last the top right
    CHECK(gl2_up_first[0] == 10 && gl2_up_first[1] == 20 && gl2_up_first[2] == 30 && gl2_up_first[3] == 255);
    CHECK(gl2_up_last[0] == 10);
    px[(size_t)s->pitch * 767] = 1;
    SDL_UpdateRect((struct SDL_Surface *)s, 0, 760, 10, 8);
    CHECK(gl2_uploads == 3 && gl2_up_first[0] == 200 && gl2_up_first[2] == 50);
    SDL_UpdateRects((struct SDL_Surface *)s, 0, NULL);
    CHECK(gl2_uploads == 4);
    CHECK(gl2_presents == 4 && stub_swaps == 4);
    CHECK(stub_flips == 0 && stub_updates == 0);
    int other = 0;
    CHECK(SDL_Flip((struct SDL_Surface *)&other) == 0);
    SDL_UpdateRect((struct SDL_Surface *)&other, 0, 0, 0, 0);
    SDL_UpdateRects((struct SDL_Surface *)&other, 0, NULL);
    CHECK(stub_flips == 1 && stub_updates == 2 && gl2_uploads == 4);
}

// A flip that reaches no frame (another thread's, without the GL context)
// swaps nothing.
static void software_flip_without_frame(void)
{
    screen_surface *s = turned_software_screen(1024, 768, 32, 0);
    CHECK(s != NULL);
    gl2_upload_ok = 0;
    CHECK(SDL_Flip((struct SDL_Surface *)s) == 0);
    CHECK(gl2_uploads == 1 && stub_swaps == 0 && gl2_presents == 0);
    CHECK(!stub_ctx_taken());                             // let go all the same
}

// A flip from a thread other than the one that set the mode (the Remote
// Desktop Client's) is drawn: the context is let go after the mode-set and
// after each flip, and taken by whichever thread flips.
static void *flip_elsewhere(void *s)
{
    const int flipped = SDL_Flip(s) == 0;
    return (void *)(intptr_t)(flipped && !stub_ctx_here());
}

static int flipped_elsewhere(screen_surface *s)
{
    pthread_t t;
    void *ok = NULL;
    return pthread_create(&t, NULL, flip_elsewhere, s) == 0 && pthread_join(t, &ok) == 0 && ok;
}

static void software_flip_from_another_thread(void)
{
    screen_surface *s = turned_software_screen(1024, 768, 32, 0);
    CHECK(s != NULL);
    if (!s) return;
    CHECK(!stub_ctx_taken());                             // let go after the mode-set
    CHECK(flipped_elsewhere(s));
    CHECK(gl2_uploads == 1 && stub_swaps == 1 && gl2_presents == 1);
    CHECK(flipped_elsewhere(s));
    CHECK(gl2_uploads == 2 && stub_swaps == 2);
    CHECK(SDL_Flip((struct SDL_Surface *)s) == 0);       // and this thread's again
    CHECK(gl2_uploads == 3 && stub_swaps == 3 && gl2_presents == 3);
    CHECK(gl2_presents_no_ctx == 0);
    CHECK(!stub_ctx_taken());
}

// While another thread has the context a flip draws nothing, and leaves it
// to that thread.
static void software_flip_while_context_held(void)
{
    screen_surface *s = turned_software_screen(1024, 768, 32, 0);
    CHECK(s != NULL);
    if (!s) return;
    CHECK(stub_hold_ctx(1) == 0);
    CHECK(flipped_elsewhere(s));
    CHECK(stub_swaps == 0 && gl2_presents == 0);
    CHECK(stub_ctx_here() && stub_ctx_taken());
    CHECK(stub_hold_ctx(0) == 0);
    CHECK(flipped_elsewhere(s));
    CHECK(stub_swaps == 1 && gl2_presents_no_ctx == 0);
}

// A new mode-set finds the old window's context current on its thread, as
// sdl12-compat left it.
static void software_mode_set_takes_the_context_back(void)
{
    CHECK(turned_software_screen(1024, 768, 32, 0) != NULL);
    CHECK(!stub_ctx_taken());
    CHECK(turned_software_screen(1024, 768, 32, 0) != NULL);
    CHECK(stub_mode_had_ctx == 1);
    CHECK(!stub_ctx_taken());
}

// A GL title's context is its own: a second mode-set finds it still current.
static void gl_mode_set_keeps_the_context(void)
{
    set_video_mode(SDL_OPENGL);
    CHECK(stub_ctx_here());
    CHECK(SDL_SetVideoMode(720, 1612, 32, SDL_OPENGL) != NULL);   // no reset between
    CHECK(stub_mode_calls == 2 && stub_mode_had_ctx == 1 && stub_ctx_here());
}

// A change to the physical palette alone is made to the one the pixels are
// read through, and shown; a logical one alone waits for the flip.
static void software_physical_palette(void)
{
    screen_surface *s = turned_software_screen(1024, 768, 8, 0);
    CHECK(s != NULL);
    if (!s) return;
    const color red = { 255, 0, 0, 0 };
    CHECK(SDL_SetPalette((struct SDL_Surface *)s, 2, &red, 0, 1) == 1);
    CHECK(stub_palette_flags == 3);
    CHECK(s->format->palette->colors[0].r == 255);
    CHECK(gl2_uploads == 1 && gl2_up_first[0] == 255);
    const color green = { 0, 255, 0, 0 };
    CHECK(SDL_SetPalette((struct SDL_Surface *)s, 1, &green, 0, 1) == 1);
    CHECK(stub_palette_flags == 1 && gl2_uploads == 1);
    struct SDL_Surface *other = SDL_CreateRGBSurface(0, 4, 4, 8, 0, 0, 0, 0);
    CHECK(other != NULL);
    SDL_SetPalette(other, 2, &red, 0, 1);
    CHECK(stub_palette_flags == 2);                       // another surface's: as it was asked
    SDL_SetColors(other, &red, 0, 1);
    CHECK(stub_palette_flags == 3 && gl2_uploads == 1);
    SDL_FreeSurface(other);
}

// SDL_DisplayFormat converts to the title's screen, as sdl12-compat does to its
// own, with the same flags kept.
static void software_display_format(void)
{
    screen_surface *s = turned_software_screen(1024, 768, 16, 0);
    CHECK(s != NULL);
    surface_head art = { 0x1000 | 0x10000 | 0x2000 | 0x1 | 0x4, NULL, 4, 4 };
    CHECK(SDL_DisplayFormat((struct SDL_Surface *)&art) != NULL);
    CHECK(s && stub_converted_to == s->format);
    CHECK(stub_converted_flags == (0x1000 | 0x10000 | 0x2000));
    CHECK(stub_display_formats == 0);
}

// Its touches land in the frame, as a GL title's do.
static void software_touch_mapped(void)
{
    CHECK(turned_software_screen(1024, 768, 16, 0) != NULL);
    stub_mouse_x = 100;
    stub_mouse_y = 200;
    stub_mouse_buttons = 1;
    int x = -1, y = -1;
    CHECK(SDL_GetMouseState(&x, &y) == 1 && x == 200 && y == 400);
}

// Touches taken in a batch land in the frame too, each event in its slot
// (PCSX ReARMed reads its input with SDL_PeepEvents).
static void peeped_touch_mapped(void)
{
    CHECK(turned_software_screen(1024, 768, 16, 0) != NULL);
    stub_mouse_x = 100;
    stub_mouse_y = 200;
    stub_mouse_buttons = 1;
    const int size = (int)(sizeof(void *) == 8 ? 24 : 20);
    stub_peep_size = size;
    unsigned char evs[3 * 24];
    memset(evs, 0xee, sizeof evs);
    queue_event(5, 255, 9, 9);
    stub_event_pending = 2;
    CHECK(SDL_PeepEvents(evs, 3, 2, 0xffffffffu) == 2);
    for (int i = 0; i < 2; i++) {
        const unsigned char *ev = evs + i * size;
        CHECK(ev[0] == 5 && ev[1] == 0);
        CHECK((ev[4] | ev[5] << 8) == 200 && (ev[6] | ev[7] << 8) == 400);
    }
    CHECK(evs[2 * size] == 0xee);                       // the third slot untouched
    queue_event(5, 255, 9, 9);
    CHECK(SDL_PeepEvents(evs, 1, 1, 0xffffffffu) == 1);  // a peek too
    CHECK((evs[4] | evs[5] << 8) == 200 && evs[1] == 0);
    queue_event(2, 3, 9, 9);                             // not a mouse event: as it was
    CHECK(SDL_PeepEvents(evs, 1, 2, 0xffffffffu) == 1 && evs[1] == 3 && (evs[4] | evs[5] << 8) == 9);
    queue_event(5, 255, 9, 9);
    memset(evs, 0xee, sizeof evs);
    evs[0] = 5;
    evs[4] = 9;
    CHECK(SDL_PeepEvents(evs, 1, 0, 0xffffffffu) == 1);  // added: the title's own, left alone
    CHECK(evs[0] == 5 && evs[1] == 0xee && evs[4] == 9 && evs[5] == 0xee);
    stub_event_pending = 0;
    stub_peep_size = 20;
}

// A drag along a turned frame is one across the picture, scaled by the
// picture's size on the card: a 320x480 frame turned on the card is 720 wide
// and 480 high there. Relative mode, where xrel,yrel are sdl12-compat's.
static void motion_turned_with_the_frame(void)
{
    pdkshim_mode_w = 320;
    pdkshim_mode_h = 480;
    pdkshim_mode_gl = 1;
    stub_mouse_buttons = 1;
    unsetenv("PDK_NO_INPUT_SCALE");
    setenv("PDK_RELATIVE_MOUSE", "1", 1);
    frame_size_on = 1;
    frame_size_w = 720;
    frame_size_h = 480;
    unsigned char ev[64];
    int x, y;
    pointer_at(360, 300, &x, &y);
    // top to the right: down the card is along the picture, left across it
    frame_turn_now = 1;
    queue_motion(30, 15);
    CHECK(SDL_PollEvent(ev) == 1 && ev[0] == 4);
    CHECK(rel_is(ev, 10, -20));         // 15 * 320 / 480, -30 * 480 / 720
    // top to the left: up the card along it, right across it
    frame_turn_now = 3;
    queue_motion(30, 15);
    CHECK(SDL_PollEvent(ev) == 1 && rel_is(ev, -10, 20));
    // the shortest short turned is the longest, not itself: frame and card
    // the same size, so nothing is scaled
    frame_size_w = 480;
    frame_size_h = 320;
    frame_turn_now = 1;
    queue_motion(0, -32768);
    CHECK(SDL_PollEvent(ev) == 1 && rel_is(ev, -32768, 0));
    frame_turn_now = 3;
    queue_motion(0, -32768);
    CHECK(SDL_PollEvent(ev) == 1 && rel_is(ev, 32767, 0));
    queue_motion(-32768, 0);
    CHECK(SDL_PollEvent(ev) == 1 && rel_is(ev, 0, -32768));
    frame_turn_now = 1;
    queue_motion(-32768, 0);
    CHECK(SDL_PollEvent(ev) == 1 && rel_is(ev, 0, 32767));
    frame_size_w = 720;
    frame_size_h = 480;
    // upright: as before, by the frame's size on the card
    frame_turn_now = 0;
    queue_motion(30, 15);
    CHECK(SDL_PollEvent(ev) == 1 && rel_is(ev, 13, 15));   // 30 * 320 / 720 = 13.3
    frame_size_on = 0;
    unsetenv("PDK_RELATIVE_MOUSE");
    stub_event_pending = 0;
}

// The title's PDL_SetOrientation, for the GLES shims to turn its frame by.
static void orientation_given_to_the_frame(void)
{
    CHECK(pdk_sdl_orientation() == 0);  // upright until it says
    CHECK(SDL_WebOsHookSetOrientation(3) == 0);
    CHECK(pdk_sdl_orientation() == 3);
    CHECK(SDL_WebOsHookSetOrientation(1) == 0);
    CHECK(pdk_sdl_orientation() == 1);
}

// A portrait software screen on a landscape or square card gets the frame,
// to be turned as a GL title's (the TouchPad's turn, and a title held on its
// side on the Q25); a landscape one on a square card stays sdl12-compat's.
static void software_frame_for_portrait_on_wide(void)
{
    const char *sizes[][2] = { { "1612", "720" }, { "720", "720" } };
    for (int i = 0; i < 2; i++) {
        stub_reset();
        gl2_w = gl2_h = 0;
        setenv("PDK_SCREEN_WIDTH", sizes[i][0], 1);
        setenv("PDK_SCREEN_HEIGHT", sizes[i][1], 1);
        unsetenv("PDK_SW_NO_FRAME");
        CHECK(SDL_SetVideoMode(320, 480, 16, 0) != NULL);
        CHECK((stub_mode_flags & SDL_OPENGL) && gl2_w == 320 && gl2_h == 480);
    }
    stub_reset();
    gl2_w = gl2_h = 0;
    CHECK(SDL_SetVideoMode(480, 320, 16, 0) != NULL);      // still 720x720
    CHECK(!(stub_mode_flags & SDL_OPENGL) && gl2_w == 0);
    stub_reset();
    gl2_w = gl2_h = 0;
    setenv("PDK_SW_NO_FRAME", "1", 1);
    CHECK(SDL_SetVideoMode(320, 480, 16, 0) != NULL);
    CHECK(!(stub_mode_flags & SDL_OPENGL) && gl2_w == 0);
    unsetenv("PDK_SW_NO_FRAME");
}

// An upright mode, a landscape window and PDK_SW_NO_FRAME keep sdl12-compat's
// own screen, as do GL titles and PDK_NO_GLES.
static void software_frame_only_when_turned(void)
{
    CHECK(turned_software_screen(320, 480, 16, 0) == stub_video_surface || stub_mode_calls == 1);
    CHECK(!(stub_mode_flags & SDL_OPENGL) && gl2_w == 0);
    CHECK(turned_software_screen(768, 768, 16, 0) != NULL && !(stub_mode_flags & SDL_OPENGL));
    stub_reset();
    setenv("PDK_SCREEN_WIDTH", "1612", 1);
    setenv("PDK_SCREEN_HEIGHT", "720", 1);
    CHECK(SDL_SetVideoMode(1024, 768, 16, 0) != NULL);
    CHECK(!(stub_mode_flags & SDL_OPENGL) && gl2_w == 0);
    const char *off[] = { "PDK_SW_NO_FRAME", "PDK_NO_GLES", "PDK_GL_NO_ROTATE" };
    for (int i = 0; i < 3; i++) {
        setenv("PDK_SCREEN_WIDTH", "720", 1);
        setenv("PDK_SCREEN_HEIGHT", "1612", 1);
        stub_reset();
        setenv(off[i], "1", 1);
        CHECK(SDL_SetVideoMode(1024, 768, 16, 0) != NULL);
        CHECK(!(stub_mode_flags & SDL_OPENGL) && gl2_w == 0);
        CHECK(SDL_GetVideoSurface() == stub_video_surface);
        unsetenv(off[i]);
    }
    CHECK(stub_surfaces_made == 0);
}

// A frame declined, or no surface for it, leaves the title upright as before:
// sdl12-compat's screen, the mode asked for again without the frame.
static void software_frame_declined(void)
{
    gl2_take = 0;
    CHECK(turned_software_screen(1024, 768, 16, 0) != NULL);
    CHECK(stub_mode_calls == 2);
    CHECK(!(stub_mode_flags & SDL_OPENGL) && (stub_mode_flags & SDL_FULLSCREEN));
    CHECK(stub_mode_w == 1024 && stub_mode_h == 768);
    CHECK(pdkshim_mode_gl == 0);
    CHECK(SDL_GetVideoSurface() == stub_video_surface);
    gl2_take = 1;
    stub_create_fail = 1;
    CHECK(turned_software_screen(1024, 768, 16, 0) != NULL);
    CHECK(stub_mode_calls == 2 && !(stub_mode_flags & SDL_OPENGL) && pdkshim_mode_gl == 0);
    CHECK(SDL_GetVideoSurface() == stub_video_surface);
    stub_create_fail = 0;
    stub_reset();
    gl2_w = 0;
    stub_mode_fail = 1;                                   // no GL window
    CHECK(SDL_SetVideoMode(1024, 768, 16, 0) != NULL);
    CHECK(stub_mode_calls == 2 && !(stub_mode_flags & SDL_OPENGL));
    CHECK(gl2_w == 0 && stub_surfaces_made == 0);
}

// A new mode-set lets the last screen go, framed or not.
// A screen given out stays a surface after new modes (PCSX ReARMed clears its
// menu through the screen of its first mode, after a GL one); the oldest of
// more than four goes.
static void software_screen_let_go(void)
{
    screen_surface *first = turned_software_screen(1024, 768, 16, 0);
    CHECK(first != NULL);
    CHECK(stub_surfaces_made == 1 && stub_surfaces_freed == 0);
    CHECK(turned_software_screen(1024, 768, 16, 0) != NULL);
    CHECK(stub_surfaces_made == 2 && stub_surfaces_freed == 0);
    CHECK(turned_software_screen(320, 480, 16, 0) != NULL);    // not turned: none of ours
    CHECK(stub_surfaces_freed == 0);
    CHECK(SDL_GetVideoSurface() == stub_video_surface);
    CHECK(first && first->w == 1024 && first->h == 768 && first->pixels != NULL);
    for (int i = 0; i < 3; i++)
        CHECK(turned_software_screen(1024, 768, 16, 0) != NULL);
    CHECK(stub_surfaces_made == 5 && stub_surfaces_freed == 0);   // four kept, one in use
    CHECK(turned_software_screen(1024, 768, 16, 0) != NULL);
    CHECK(stub_surfaces_made == 6 && stub_surfaces_freed == 1);   // the first let go
}

// A flip of the screen given out for an earlier mode is a flip of the screen
// now: a swap after a GL mode (PCSX ReARMed's menu), as on Palm's SDL, where
// the screen stayed one surface. The GL screen itself is flipped by SDL.
static void kept_screen_flips_the_current_one(void)
{
    stub_reset();
    screen_surface *first = turned_software_screen(640, 480, 32, 0);
    CHECK(first != NULL);
    void *gl = SDL_SetVideoMode(640, 480, 16, SDL_OPENGL);
    CHECK(gl != NULL && gl != (void *)first);
    const int swaps = stub_swaps, flips = stub_flips, updates = stub_updates;
    CHECK(SDL_Flip((struct SDL_Surface *)first) == 0);
    CHECK(stub_swaps == swaps + 1 && stub_flips == flips);
    SDL_UpdateRect((struct SDL_Surface *)first, 0, 0, 0, 0);
    CHECK(stub_swaps == swaps + 2 && stub_updates == updates);
    CHECK(SDL_Flip(gl) == 0);
    CHECK(stub_flips == flips + 1 && stub_swaps == swaps + 2);
}

// A screen drawn into after a GL mode (PCSX ReARMed's menu, once it has torn
// its GL probe down without a mode-set) gets its software mode again, with
// that surface the screen, and what it drew reaches the frame.
static void kept_screen_drawn_gets_its_mode(void)
{
    stub_reset();
    screen_surface *first = turned_software_screen(640, 480, 16, 0);
    CHECK(first != NULL && first->pixels != NULL);
    CHECK(SDL_SetVideoMode(640, 480, 16, SDL_OPENGL) != NULL);
    CHECK(stub_mode_flags & SDL_OPENGL);
    ((uint16_t *)first->pixels)[0] = 0xF800;           // red, top left
    const int uploads = gl2_uploads, calls = stub_mode_calls;
    CHECK(SDL_Flip((struct SDL_Surface *)first) == 0);
    CHECK(stub_mode_calls == calls + 1);                // its mode again
    CHECK(gl2_uploads == uploads + 1);                  // and its pixels shown
    CHECK(SDL_GetVideoSurface() == (void *)first);
    CHECK(first->w == 640 && first->h == 480 && first->pixels != NULL);
    CHECK(SDL_Flip((struct SDL_Surface *)first) == 0);  // the screen now: no mode-set
    CHECK(stub_mode_calls == calls + 1 && gl2_uploads == uploads + 2);
    // a GL title's own frame, nothing drawn into the old screen: only a swap
    stub_reset();
    screen_surface *again = turned_software_screen(640, 480, 16, 0);
    CHECK(SDL_SetVideoMode(640, 480, 16, SDL_OPENGL) != NULL);
    const int calls2 = stub_mode_calls, swaps = stub_swaps;
    CHECK(SDL_Flip((struct SDL_Surface *)again) == 0);
    CHECK(stub_mode_calls == calls2 && stub_swaps == swaps + 1);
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

// The shim takes the title's quit, for the card's Wayland proxies, and hands
// it on as it came.
extern int stub_quits, stub_subsystem_quits;
extern unsigned stub_quit_flags;
void SDL_Quit(void);
void SDL_QuitSubSystem(uint32_t flags);

static void quit_reaches_sdl(void)
{
    set_video_mode(0);
    SDL_QuitSubSystem(0x10);                            // audio only
    CHECK(stub_subsystem_quits == 1 && stub_quit_flags == 0x10 && stub_quits == 0);
    SDL_QuitSubSystem(0x20);                            // video
    CHECK(stub_subsystem_quits == 2 && stub_quit_flags == 0x20 && stub_quits == 0);
    SDL_Quit();
    SDL_Quit();                                         // and atexit's, after the title's own
    CHECK(stub_subsystem_quits == 2 && stub_quits == 2);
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
    failed += run("a motion's relative move is from the last touch taken", motion_rel_from_last_taken);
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
    failed += run("the device's tilt reaches joystick 0", tilt_reaches_the_axes);
    failed += run("PDK_ACCEL_FLIP negates axes", tilt_flipped_on_request);
    failed += run("joystick 0 is level without the sensor", level_without_sensor);
    failed += run("a landscape software screen gets a frame", landscape_software_screen_framed);
    failed += run("a flip fills the frame through the palette", software_flip_fills_the_frame);
    failed += run("a GL screen has pixels", gl_screen_has_pixels);
    failed += run("a framed GL screen's pixels cover its width", framed_gl_screen_pixels_cover_its_width);
    failed += run("a software mode-set shows a blank frame", software_mode_set_shows_a_blank_frame);
    failed += run("a flip that reaches no frame swaps nothing", software_flip_without_frame);
    failed += run("a physical palette change is shown", software_physical_palette);
    failed += run("SDL_DisplayFormat converts to the title's screen", software_display_format);
    failed += run("a framed software title's touch is mapped", software_touch_mapped);
    failed += run("a frame only for a landscape screen on an upright card",
                  software_frame_only_when_turned);
    failed += run("a portrait screen on a landscape or square card gets a frame",
                  software_frame_for_portrait_on_wide);
    failed += run("a drag along a turned frame is one across the picture", motion_turned_with_the_frame);
    failed += run("the tilt turns with the frame", tilt_turned_with_the_frame);
    failed += run("the title's orientation is given to the frame", orientation_given_to_the_frame);
    failed += run("a declined frame leaves the title upright", software_frame_declined);
    failed += run("a screen stays a surface after new modes", software_screen_let_go);
    failed += run("a flip of an earlier screen is a flip of the screen now",
                  kept_screen_flips_the_current_one);
    failed += run("a screen drawn after a GL mode gets its mode again",
                  kept_screen_drawn_gets_its_mode);
    failed += run("touches taken in a batch are mapped", peeped_touch_mapped);
    failed += run("a flip from another thread is drawn", software_flip_from_another_thread);
    failed += run("a flip while another thread has the context is not", software_flip_while_context_held);
    failed += run("a new mode-set takes the context back first", software_mode_set_takes_the_context_back);
    failed += run("a GL title's mode-set keeps its context", gl_mode_set_keeps_the_context);
    failed += run("a quit is handed on to SDL", quit_reaches_sdl);
    printf("%s\n", failed ? "FAILED" : "all passed");
    return failed != 0;
}
