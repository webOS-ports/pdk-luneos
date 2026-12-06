// Stands in for what sits behind the SDL shim in test_sdl_shim: built as
// libSDL2-2.0.so.0, the name the shim dlopen()s to reach SDL2, and linked after
// the shim, so that its SDL_SetVideoMode is the one the shim's RTLD_NEXT finds
// (sdl12-compat's, on a device). It records what reached it.

#include <pthread.h>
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

// The GL window's one context, which one thread at a time may have current, as
// with EGL (a second thread's eglMakeCurrent fails with EGL_BAD_ACCESS).
static char stub_window, stub_context;
static pthread_mutex_t stub_ctx_lock = PTHREAD_MUTEX_INITIALIZER;
static int stub_ctx_owned;                   // some thread has it current
static _Thread_local int stub_ctx_mine;      // this thread has it current
int stub_mode_had_ctx;          // the context was this thread's when a mode-set came
int stub_make_current_calls;

// the shim calls this through a pointer of its own type, which clang's
// -fsanitize=function checks, so the type is the same (and stays incomplete)
struct SDL_Surface;
static _Alignas(16) char surface[256];  // larger than the shim's SDL_Surface

// SDL2's allocator, which sdl12-compat frees the screen's pixels with
int stub_callocs, stub_frees;
size_t stub_calloc_bytes;               // the size of the last
void *SDL_calloc(size_t n, size_t size);
void *SDL_calloc(size_t n, size_t size)
{
    stub_callocs++;
    stub_calloc_bytes = n * size;
    return calloc(n, size);
}
void SDL_free(void *p);
void SDL_free(void *p)
{
    if (p)
        stub_frees++;
    free(p);
}

// The screen's SDL 1.2 head as sdl12-compat fills it for a GL mode: its
// size, a pitch for its width, and no pixels unless a test gives some (from
// malloc: they are freed at the next mode-set, as sdl12-compat frees them).
struct stub_format { void *palette; uint8_t bits, bytes; };
struct stub_head {
    uint32_t flags;
    struct stub_format *format;
    int w, h;
    uint16_t pitch;
    void *pixels;
};
static struct stub_format stub_gl_format;
void *stub_gl_pixels;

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
    stub_mode_had_ctx = 0;
    stub_make_current_calls = 0;
    struct stub_head *head = (struct stub_head *)(void *)surface;
    free(head->pixels);                     // a test's leftover screen
    head->pixels = NULL;
    stub_callocs = stub_frees = 0;
    pthread_mutex_lock(&stub_ctx_lock);
    stub_ctx_owned = 0;
    pthread_mutex_unlock(&stub_ctx_lock);
    stub_ctx_mine = 0;
}

void *SDL_GL_GetCurrentWindow(void) { return stub_ctx_mine ? &stub_window : NULL; }
void *SDL_GL_GetCurrentContext(void) { return stub_ctx_mine ? &stub_context : NULL; }

// SDL2's: ctx NULL lets this thread's context go, whatever the window (NULL
// too); another thread's is refused.
int SDL_GL_MakeCurrent(void *window, void *ctx)
{
    stub_make_current_calls++;
    if (ctx && (window != &stub_window || ctx != &stub_context))
        return -1;
    pthread_mutex_lock(&stub_ctx_lock);
    int r = 0;
    if (!ctx) {
        if (stub_ctx_mine)
            stub_ctx_owned = 0;
        stub_ctx_mine = 0;
    } else if (!stub_ctx_mine) {
        if (stub_ctx_owned)
            r = -1;
        else
            stub_ctx_owned = stub_ctx_mine = 1;
    }
    pthread_mutex_unlock(&stub_ctx_lock);
    return r;
}

// For the tests: hold the context on this thread (another thread's, as far as
// a flip elsewhere can tell), or let it go.
int stub_hold_ctx(int hold) { return SDL_GL_MakeCurrent(&stub_window, hold ? &stub_context : NULL); }

// For the tests: whether this thread has the context, whether any has.
int stub_ctx_here(void) { return stub_ctx_mine; }
int stub_ctx_taken(void)
{
    pthread_mutex_lock(&stub_ctx_lock);
    const int r = stub_ctx_owned;
    pthread_mutex_unlock(&stub_ctx_lock);
    return r;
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
    const char *d = getenv("SDL_RENDER_DRIVER");
    strncpy(stub_render_driver, d ? d : "", sizeof stub_render_driver - 1);
    stub_render_driver[sizeof stub_render_driver - 1] = 0;
    stub_mode_flags = flags;
    stub_mode_calls++;
    stub_mode_w = w;
    stub_mode_h = h;
    stub_mode_had_ctx = stub_ctx_mine;
    struct stub_head *head = (struct stub_head *)(void *)surface;
    SDL_free(head->pixels);
    head->pixels = NULL;
    if (stub_mode_fail > 0) {
        stub_mode_fail--;
        return NULL;
    }
    // sdl12-compat makes a GL window's new context current on the thread that
    // set the mode (the old one went with the old window)
    if (flags & 0x2) {                      // SDL_OPENGL
        pthread_mutex_lock(&stub_ctx_lock);
        stub_ctx_owned = stub_ctx_mine = 1;
        pthread_mutex_unlock(&stub_ctx_lock);
        stub_gl_format.bits = (uint8_t)bpp;
        stub_gl_format.bytes = (uint8_t)((bpp + 7) / 8);
        head->flags = flags;
        head->format = &stub_gl_format;
        head->w = w;
        head->h = h;
        head->pitch = (uint16_t)(w * stub_gl_format.bytes);
        head->pixels = stub_gl_pixels;
        stub_gl_pixels = NULL;
    }
    return (struct SDL_Surface *)surface;
}

// SDL2's own calls of the names sdl12-compat has too: counted, as a call of
// sdl12-compat's that reached them by name. test_sdl_shim_local has SDL2 ahead of
// sdl12-compat in the global scope; test_sdl_shim has it after.
int stub_sdl2_calls;
int SDL_GL_LoadLibrary(const char *path) { (void)path; stub_sdl2_calls++; return 0; }
struct SDL_Surface *SDL_CreateRGBSurface(uint32_t flags, int w, int h, int depth, uint32_t r,
                                         uint32_t g, uint32_t b, uint32_t a);
struct SDL_Surface *SDL_CreateRGBSurface(uint32_t flags, int w, int h, int depth, uint32_t r,
                                         uint32_t g, uint32_t b, uint32_t a)
{
    (void)flags; (void)w; (void)h; (void)depth; (void)r; (void)g; (void)b; (void)a;
    stub_sdl2_calls++;
    return NULL;
}
void SDL_FreeSurface(struct SDL_Surface *s);
void SDL_FreeSurface(struct SDL_Surface *s) { (void)s; stub_sdl2_calls++; }
struct SDL_Surface *SDL_ConvertSurface(struct SDL_Surface *s, const void *format, uint32_t flags);
struct SDL_Surface *SDL_ConvertSurface(struct SDL_Surface *s, const void *format, uint32_t flags)
{
    (void)s; (void)format; (void)flags;
    stub_sdl2_calls++;
    return NULL;
}
void *SDL_GL_GetProcAddress(const char *name) { (void)name; stub_sdl2_calls++; return NULL; }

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

// SDL 1.2's batch call, as sdl12-compat has it: SDL_GETEVENT/PEEKEVENT hand
// out the pending event, copied into each slot of the given size
// (stub_peep_size, SDL 1.2's SDL_Event), as many times as are pending;
// SDL_ADDEVENT takes them all.
int stub_peep_size = 20;
int SDL_PeepEvents(void *events, int numevents, int action, unsigned mask);
int SDL_PeepEvents(void *events, int numevents, int action, unsigned mask)
{
    (void)mask;
    if (action == 0)                // SDL_ADDEVENT: all of them queued
        return numevents;
    if (action != 1 && action != 2)
        return 0;
    int n = 0;
    while (n < numevents && stub_event_pending) {
        memcpy((unsigned char *)events + (size_t)n * (size_t)stub_peep_size, stub_event, (size_t)stub_peep_size);
        if (action == 2)
            stub_event_pending--;
        n++;
        if (action == 1)
            break;
    }
    return n;
}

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
