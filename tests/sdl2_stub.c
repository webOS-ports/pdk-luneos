// Stands in for what sits behind the SDL shim in test_sdl_shim: built as
// libSDL2-2.0.so.0, the name the shim dlopen()s to reach SDL2, and linked after
// the shim, so that its SDL_SetVideoMode is the one the shim's RTLD_NEXT finds
// (sdl12-compat's, on a device). It records what reached it.

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int stub_attr[32];              // the last value set per SDL2 attribute, -1: not set
int stub_attr_calls;
char stub_render_driver[32];    // SDL_RENDER_DRIVER when SDL_SetVideoMode ran
uint32_t stub_mode_flags;
int stub_mode_calls;
int stub_mode_w, stub_mode_h;   // the size of the last mode asked for
int stub_mode_fail;             // how many mode-sets to fail before succeeding

// the shim calls this through a pointer of its own type, which clang's
// -fsanitize=function checks, so the type is the same (and stays incomplete)
struct SDL_Surface;
static _Alignas(16) char surface[256];  // larger than the shim's SDL_Surface

void stub_reset(void)
{
    for (int i = 0; i < 32; i++)
        stub_attr[i] = -1;
    stub_attr_calls = 0;
    stub_render_driver[0] = 0;
    stub_mode_flags = 0;
    stub_mode_calls = 0;
    stub_mode_w = stub_mode_h = 0;
    stub_mode_fail = 0;
}

// SDL2's, reached through the shim's dlopen handle; also SDL 1.2's, which the
// shim's own SDL_GL_SetAttribute forwards to and these tests do not call
int SDL_GL_SetAttribute(int attr, int value)
{
    if (attr >= 0 && attr < 32)
        stub_attr[attr] = value;
    stub_attr_calls++;
    return 0;
}

int SDL_GL_GetAttribute(int attr, int *value)
{
    *value = attr >= 0 && attr < 32 ? stub_attr[attr] : -1;
    return 0;
}

struct SDL_Surface *SDL_SetVideoMode(int w, int h, int bpp, uint32_t flags)
{
    (void)bpp;
    const char *d = getenv("SDL_RENDER_DRIVER");
    strncpy(stub_render_driver, d ? d : "", sizeof stub_render_driver - 1);
    stub_render_driver[sizeof stub_render_driver - 1] = 0;
    stub_mode_flags = flags;
    stub_mode_calls++;
    stub_mode_w = w;
    stub_mode_h = h;
    if (stub_mode_fail > 0) {
        stub_mode_fail--;
        return NULL;
    }
    return (struct SDL_Surface *)surface;
}

int SDL_GL_LoadLibrary(const char *path) { (void)path; return 0; }
void *SDL_GL_GetProcAddress(const char *name) { (void)name; return NULL; }

// a GL function of the GL library's, global as Mesa's can be: no shim's wrapper
void glDrawArrays(unsigned mode, int first, int count);
void glDrawArrays(unsigned mode, int first, int count) { (void)mode; (void)first; (void)count; }

// sdl12-compat's event calls: hand out stub_event once per stub_event_pending.
unsigned char stub_event[64];
int stub_event_pending;

static int next_event(void *event)
{
    if (!stub_event_pending)
        return 0;
    stub_event_pending--;
    if (event)
        memcpy(event, stub_event, sizeof stub_event);
    return 1;
}

int SDL_PollEvent(void *event) { return next_event(event); }
int SDL_WaitEvent(void *event) { return next_event(event); }

// SDL2's (and sdl12-compat's) pointer: window pixels and buttons.
int stub_mouse_x, stub_mouse_y;
unsigned stub_mouse_buttons;

// SDL2's own: Uint32 buttons. sdl12-compat's SDL 1.2 one (Uint8) is in
// sdl12_stub.c, the library the shim's RTLD_NEXT reaches first.
uint32_t SDL_GetMouseState(int *x, int *y)
{
    if (x) *x = stub_mouse_x;
    if (y) *y = stub_mouse_y;
    return stub_mouse_buttons;
}

// sdl12-compat's event filter: the one set, and a way to run it on stub_event
// as sdl12-compat does when an event is queued.
typedef int (*stub_filter_fn)(const void *);
static stub_filter_fn stub_filter;
void SDL_SetEventFilter(stub_filter_fn f) { stub_filter = f; }
int stub_filter_set(void) { return stub_filter != NULL; }
int stub_run_filter(void) { return stub_filter ? stub_filter(stub_event) : -1; }

// sdl12-compat's video info, which tells the panel
typedef struct sdl12_videoinfo { uint32_t flags, video_mem; void *vfmt; int current_w, current_h; } stub_videoinfo;
stub_videoinfo stub_vi = { 0x1, 0, NULL, 720, 1612 };
const stub_videoinfo *SDL_GetVideoInfo(void) { return &stub_vi; }
